/* VB100a Pro: RTC power button and volume keys on Meson6 SAR ADC channel 4. */
#include <linux/delay.h>
#include <linux/input.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define RTC_POWER_LEVEL	BIT(2)
#define G04_AO_WAKE_REASON	0xc8100008
#define G04_WAKE_POWER_KEY	0x1234abcd
#define ADC_CONTROL	0x00
#define ADC_CHANNELS	0x04
#define ADC_AVERAGE	0x08
#define ADC_CONFIG	0x0c
#define ADC_DELAY	0x10
#define ADC_FIFO	0x18
#define ADC_AUX_SWITCH	0x1c
#define ADC_IDLE_SWITCH	0x24
#define ADC_ENGINE	BIT(0)
#define ADC_START	BIT(2)
#define ADC_STOP	BIT(14)
#define ADC_BUSY	(BIT(28) | BIT(29) | BIT(30))
#define ADC_FIFO_COUNT	GENMASK(25, 21)
#define ADC_CHANNEL	4
#define ADC_VOLUME_DOWN	168
#define ADC_VOLUME_UP	107
#define ADC_KEY_MARGIN	20
#define POLL_INTERVAL	20
#define DEBOUNCE_SAMPLES 3

struct g04_key_state {
	unsigned int candidate;
	unsigned int active;
	unsigned int samples;
	bool released;
};

struct g04_keys {
	void __iomem *rtc;
	void __iomem *adc;
	void __iomem *wake_reason;
	struct input_dev *input;
	struct delayed_work poll;
	struct g04_key_state power;
	struct g04_key_state volume;
};

static void g04_update_bits(void __iomem *reg, u32 mask, u32 value)
{
	writel((readl(reg) & ~mask) | value, reg);
}

static void g04_keys_configure(struct g04_keys *keys)
{
	void __iomem *adc = keys->adc;

	/* Keep the RTC input setup and ADC sampling timings of the G04 board. */
	g04_update_bits(keys->rtc, BIT(11), 0);
	g04_update_bits(keys->rtc + 4, BIT(3), 0);
	writel(0, adc + ADC_CONTROL);
	g04_update_bits(adc + ADC_CONFIG,
			GENMASK(15, 0) | GENMASK(23, 21) | GENMASK(30, 28),
			10 | (20 << 10) | BIT(21) | BIT(30));
	g04_update_bits(adc + ADC_DELAY, GENMASK(25, 16) | GENMASK(9, 0),
			(10 << 16) | BIT(24) | 10);
	writel(ADC_CHANNEL, adc + ADC_CHANNELS);
	/* Eight samples, with the unused touchscreen switches left open. */
	g04_update_bits(adc + ADC_AVERAGE, (3 << 8) | (3 << 24), 3 << 8);
	g04_update_bits(adc + ADC_AUX_SWITCH, GENMASK(6, 0) | GENMASK(16, 14),
			0x0c | (ADC_CHANNEL << 14));
	g04_update_bits(adc + ADC_IDLE_SWITCH, GENMASK(9, 0) | GENMASK(26, 16),
			0x0c | (ADC_CHANNEL << 7) | (0x0e << 16) | (ADC_CHANNEL << 23));
}

static int g04_volume_key(void __iomem *adc)
{
	u32 status;
	unsigned int count, sum = 0;
	int i, value;

	writel(ADC_ENGINE, adc + ADC_CONTROL);
	writel(ADC_ENGINE | ADC_START, adc + ADC_CONTROL);
	/* The original controller needs a bus cycle before reporting busy. */
	readl(adc + ADC_CHANNELS);
	for (i = 0; i < 100; i++) {
		status = readl(adc + ADC_CONTROL);
		if (!(status & ADC_BUSY) && (status & ADC_FIFO_COUNT))
			break;
		udelay(5);
	}
	writel(ADC_ENGINE | ADC_STOP, adc + ADC_CONTROL);
	count = (readl(adc + ADC_CONTROL) & ADC_FIFO_COUNT) >> 21;
	/* The vendor driver discards the first sample when averaging. */
	if (count > 1) {
		readl(adc + ADC_FIFO);
		count--;
	}
	for (i = 0; i < count; i++)
		sum += readl(adc + ADC_FIFO) & 1023;
	writel(0, adc + ADC_CONTROL);
	if (!count)
		return 0;
	value = sum / count;
	if (abs(value - ADC_VOLUME_DOWN) <= ADC_KEY_MARGIN)
		return KEY_VOLUMEDOWN;
	if (abs(value - ADC_VOLUME_UP) <= ADC_KEY_MARGIN)
		return KEY_VOLUMEUP;
	return 0;
}

static void g04_report_key(struct input_dev *input, struct g04_key_state *state,
			   unsigned int key)
{
	/* A button held during boot must be released before generating events. */
	if (!key)
		state->released = true;
	if (!state->released)
		return;
	if (state->candidate != key) {
		state->candidate = key;
		state->samples = 0;
	}
	if (state->active == key || ++state->samples < DEBOUNCE_SAMPLES)
		return;
	if (state->active)
		input_report_key(input, state->active, 0);
	if (key)
		input_report_key(input, key, 1);
	state->active = key;
	input_sync(input);
}

static void g04_keys_poll(struct work_struct *work)
{
	struct g04_keys *keys = container_of(to_delayed_work(work), struct g04_keys, poll);

	g04_report_key(keys->input, &keys->power,
		       (readl(keys->rtc + 4) & RTC_POWER_LEVEL) ? 0 : KEY_POWER);
	g04_report_key(keys->input, &keys->volume, g04_volume_key(keys->adc));
	schedule_delayed_work(&keys->poll, msecs_to_jiffies(POLL_INTERVAL));
}

static int g04_keys_open(struct input_dev *input)
{
	struct g04_keys *keys = input_get_drvdata(input);

	g04_keys_configure(keys);
	schedule_delayed_work(&keys->poll, 0);
	return 0;
}

static void g04_keys_close(struct input_dev *input)
{
	struct g04_keys *keys = input_get_drvdata(input);

	cancel_delayed_work_sync(&keys->poll);
	g04_update_bits(keys->adc + ADC_CONFIG, BIT(21) | BIT(30), 0);
}

#ifdef CONFIG_PM_SLEEP
static int g04_keys_suspend(struct device *dev)
{
	struct g04_keys *keys = dev_get_drvdata(dev);

	mutex_lock(&keys->input->mutex);
	cancel_delayed_work_sync(&keys->poll);
	mutex_unlock(&keys->input->mutex);
	return 0;
}

static int g04_keys_resume(struct device *dev)
{
	struct g04_keys *keys = dev_get_drvdata(dev);
	struct input_dev *input = keys->input;
	bool power_wake;

	power_wake = keys->wake_reason &&
		     readl(keys->wake_reason) == G04_WAKE_POWER_KEY;
	if (power_wake)
		writel(0, keys->wake_reason);

	mutex_lock(&input->mutex);
	if (input->users) {
		g04_keys_configure(keys);
		if (power_wake) {
			/* The firmware saw Power even if it was released before resume. */
			if (keys->power.active) {
				input_report_key(input, KEY_POWER, 0);
				input_sync(input);
			}
			input_report_key(input, KEY_POWER, 1);
			input_sync(input);
			input_report_key(input, KEY_POWER, 0);
			input_sync(input);
			memset(&keys->power, 0, sizeof(keys->power));
		}
		schedule_delayed_work(&keys->poll, 0);
	}
	mutex_unlock(&input->mutex);
	return 0;
}
#endif

static SIMPLE_DEV_PM_OPS(g04_keys_pm, g04_keys_suspend, g04_keys_resume);

static int g04_keys_probe(struct platform_device *pdev)
{
	struct g04_keys *keys;
	struct input_dev *input;

	keys = devm_kzalloc(&pdev->dev, sizeof(*keys), GFP_KERNEL);
	if (!keys)
		return -ENOMEM;
	keys->rtc = devm_ioremap_resource(&pdev->dev, platform_get_resource(pdev, IORESOURCE_MEM, 0));
	if (IS_ERR(keys->rtc))
		return PTR_ERR(keys->rtc);
	keys->adc = devm_ioremap_resource(&pdev->dev, platform_get_resource(pdev, IORESOURCE_MEM, 1));
	if (IS_ERR(keys->adc))
		return PTR_ERR(keys->adc);
	if (IS_ENABLED(CONFIG_MESON6_G04_SUSPEND))
		keys->wake_reason = devm_ioremap(&pdev->dev, G04_AO_WAKE_REASON, 4);
	input = devm_input_allocate_device(&pdev->dev);
	if (!input)
		return -ENOMEM;
	keys->input = input;
	platform_set_drvdata(pdev, keys);
	INIT_DELAYED_WORK(&keys->poll, g04_keys_poll);
	input->name = "G04 Power and Volume Keys";
	input->id.bustype = BUS_HOST;
	input->open = g04_keys_open;
	input->close = g04_keys_close;
	input_set_drvdata(input, keys);
	input_set_capability(input, EV_KEY, KEY_POWER);
	input_set_capability(input, EV_KEY, KEY_VOLUMEUP);
	input_set_capability(input, EV_KEY, KEY_VOLUMEDOWN);
	return input_register_device(input);
}

static const struct of_device_id g04_keys_match[] = {
	{ .compatible = "ddev-io,meson6-g04-keys" },
	{ }
};
MODULE_DEVICE_TABLE(of, g04_keys_match);

static struct platform_driver g04_keys_driver = {
	.probe = g04_keys_probe,
	.driver = {
		.name = "meson6-g04-keys",
		.of_match_table = g04_keys_match,
		.pm = &g04_keys_pm,
	},
};
module_platform_driver(g04_keys_driver);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("G04 power and volume buttons");
