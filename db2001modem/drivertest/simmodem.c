// SPDX-License-Identifier: GPL-2.0
/*
 * The driver db2001-modem.c, unchanged, on a simulated UART with a simulated DB2001 behind it,
 * for a kernel on a PC (vmtest.sh). The modem checks the line's rules and, as the real one does,
 * takes in nothing any more once they are broken. What it knows is from NOTES-modem-audio.md
 * 12.38; the real one may have rules that nobody has found yet.
 *
 * Bytes that arrive while the driver allows STOP mode are lost, as on the phone.
 */
#include <linux/gpio/driver.h>
#include <linux/gpio/machine.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/irq_sim.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/platform_device.h>

static u32 sim_readl(const volatile void __iomem *addr);
static void sim_writel(u32 val, volatile void __iomem *addr);
#undef readl
#undef writel
#define readl(a)	sim_readl(a)
#define writel(v, a)	sim_writel(v, a)
#undef module_platform_driver
#define module_platform_driver(d)
#include DRIVER

#define BYTE_NS		86806	/* 115200 8N1 */
#define FIFO		64

static bool deaf, stuck;	/* never wakes up, never goes to sleep */
static int lose;		/* requests to leave without an answer */
static int status;		/* in the replies */
static int delay_ms = 12;	/* from a frame to its answer */
static int violations, frames, wakes, lost;
module_param(deaf, bool, 0644);
module_param(stuck, bool, 0644);
module_param(lose, int, 0644);
module_param(status, int, 0644);
module_param(delay_ms, int, 0644);
module_param(violations, int, 0644);
module_param(frames, int, 0644);
module_param(wakes, int, 0644);
module_param(lost, int, 0644);

static DEFINE_RAW_SPINLOCK(sim_lock);
static struct platform_device *sim_pdev;
static struct irq_domain *sim_irqs;
static int uart_irq, cts_irq;
static struct task_struct *sim_task;

static u32 lcr = UART_LCR_SBC, ier;
static u8 rx[1024];
static int rx_n;
static bool rx_overrun;
static ktime_t tx_end;			/* the last byte is out */

static bool awake, cts_low, hung, frame_seen;
static ktime_t wake_at, sleep_at, last_frame_end;
static u8 in[300];
static int in_n;
static struct { u8 b[200]; int n; ktime_t at; } out[16];	/* at 0: waits for a wake-up */

/* ---- all below with sim_lock held ---- */

static void raise_irq(int irq)
{
	irq_set_irqchip_state(irq, IRQCHIP_STATE_PENDING, true);
}

static void set_cts(bool low)
{
	if (low && !cts_low)
		raise_irq(cts_irq);
	cts_low = low;
}

static void queue_out(const u8 *payload, int n, ktime_t at)
{
	u16 fcs = crc_ccitt(0xffff, payload, n);
	int i;

	for (i = 0; i < ARRAY_SIZE(out) && out[i].n; i++)
		;
	if (i == ARRAY_SIZE(out))
		return;
	put_unaligned_le16(n + 2, out[i].b);
	memcpy(out[i].b + 2, payload, n);
	put_unaligned_le16(fcs, out[i].b + 2 + n);
	out[i].n = n + 4;
	out[i].at = at;
}

static void violation(const char *what)
{
	static const u8 link_err[] = { 0, 2, 0, 0 };

	violations++;
	pr_err("simmodem: RULE BROKEN: %s\n", what);
	if (!hung)
		queue_out(link_err, sizeof(link_err), ktime_get());
	hung = true;
}

static bool wants_to_send(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(out); i++)
		if (out[i].n && !out[i].at)
			return true;
	return false;
}

static void to_uart(int i)
{
	struct db2001_modem *m = platform_get_drvdata(sim_pdev);

	if (!cpu_latency_qos_request_active(&m->qos)) {
		pr_err("simmodem: %d bytes lost: the driver allows STOP mode\n", out[i].n);
		lost++;
	} else if (rx_n + out[i].n > sizeof(rx)) {
		rx_overrun = true;
	} else {
		memcpy(rx + rx_n, out[i].b, out[i].n);
		rx_n += out[i].n;
		if (ier)
			raise_irq(uart_irq);
	}
	out[i].n = 0;
}

static void frame_received(void)
{
	const u8 *p = in + 2;
	int n = in_n - 4, len = 4;
	u8 reply[18 + 67] = { 22, 0 };

	frames++;
	frame_seen = true;
	if (get_unaligned_le16(in + in_n - 2) != crc_ccitt(0xffff, p, n)) {
		violation("bad checksum");
		return;
	}
	if (hung)
		return;
	if (lose > 0) {
		lose--;
		return;
	}
	if (p[0] == 0) {		/* RADIO_SET */
		u8 r[3] = { 0, 0x28, p[2] };

		queue_out(r, 3, ktime_add_ms(ktime_get(), delay_ms));
		return;
	}
	if (n < 26)
		return;
	len = p[22] == 34 ? 8 : p[22] == 7 ? 67 : 4;
	if (status)
		len = 0;
	put_unaligned_le32(9, reply + 2);
	put_unaligned_le32(status, reply + 6);
	memcpy(reply + 10, p + 10, 4);
	put_unaligned_le32(len, reply + 14);
	if (len == 67)
		reply[18 + 4 + 40] = 80;	/* battery record: percent */
	queue_out(reply, 18 + len, ktime_add_ms(ktime_get(), delay_ms));
}

static void byte_from_uart(u8 c)
{
	ktime_t t = ktime_get();

	if (lcr & UART_LCR_SBC)
		violation("a byte during the break");
	else if (!awake)
		violation("a byte while the modem does not listen");
	if (!in_n && last_frame_end && ktime_ms_delta(t, last_frame_end) < 299)
		violation("less than 300 ms between two frames");
	if (ktime_before(tx_end, t))
		tx_end = t;
	tx_end = ktime_add_ns(tx_end, BYTE_NS);
	if (ktime_to_ns(ktime_sub(tx_end, t)) > (FIFO + 1) * (s64)BYTE_NS)
		violation("the transmit FIFO is full");
	in[in_n++] = c;
	if (in_n >= 2 && in_n == get_unaligned_le16(in) + 2) {
		frame_received();
		in_n = 0;
	} else if (in_n == sizeof(in)) {
		violation("no frame");
		in_n = 0;
	}
}

static void set_lcr(u32 val)
{
	ktime_t t = ktime_get();

	if ((lcr ^ val) & ~UART_LCR_SBC)
		violation("the line control was changed");
	if (lcr & ~val & UART_LCR_SBC) {		/* break off */
		wakes++;
		if (frame_seen)
			violation("a wake-up before the modem slept (CTS high) again");
		wake_at = ktime_add_us(t, 1000);
		sleep_at = 0;
	} else if (~lcr & val & UART_LCR_SBC) {		/* break on */
		if (in_n || ktime_before(t, tx_end))
			violation("the break cut a frame off");
		if (frame_seen)
			last_frame_end = t;
		wake_at = 0;
		sleep_at = ktime_add_ms(t, frame_seen ? 15 : 3);
	}
	lcr = val;
}

static u32 sim_readl(const volatile void __iomem *addr)
{
	struct db2001_modem *m = platform_get_drvdata(sim_pdev);
	unsigned long flags;
	ktime_t t = ktime_get();
	u32 v = 0;

	raw_spin_lock_irqsave(&sim_lock, flags);
	switch ((addr - m->base) >> 2) {
	case UART_RX:
		if (rx_n) {
			v = rx[0];
			memmove(rx, rx + 1, --rx_n);
		}
		break;
	case UART_IIR:
		v = rx_n && (ier & UART_IER_RDI) ? UART_IIR_RDI : UART_IIR_NO_INT;
		break;
	case UART_LCR:
		v = lcr;
		break;
	case UART_LSR:
		v = rx_n ? UART_LSR_DR : 0;
		if (rx_overrun)
			v |= UART_LSR_OE;
		rx_overrun = false;
		if (!ktime_before(t, ktime_sub_ns(tx_end, BYTE_NS)))
			v |= UART_LSR_THRE;
		if (!ktime_before(t, tx_end))
			v |= UART_LSR_TEMT;
		break;
	}
	raw_spin_unlock_irqrestore(&sim_lock, flags);
	return v;
}

static void sim_writel(u32 val, volatile void __iomem *addr)
{
	struct db2001_modem *m = platform_get_drvdata(sim_pdev);
	unsigned long flags;

	raw_spin_lock_irqsave(&sim_lock, flags);
	switch ((addr - m->base) >> 2) {
	case UART_TX:
		byte_from_uart(val);
		break;
	case UART_IER:
		ier = val;
		if (ier && rx_n)
			raise_irq(uart_irq);
		break;
	case UART_LCR:
		set_lcr(val);
		break;
	default:
		violation("a register that is not to be written");
	}
	raw_spin_unlock_irqrestore(&sim_lock, flags);
}

static int sim_thread(void *unused)
{
	unsigned long flags;
	int i;

	while (!kthread_should_stop()) {
		ktime_t t = ktime_get();

		raw_spin_lock_irqsave(&sim_lock, flags);
		if (wake_at && ktime_after(t, wake_at) && !deaf) {
			wake_at = 0;
			awake = true;
			set_cts(true);
			for (i = 0; i < ARRAY_SIZE(out); i++)
				if (out[i].n && !out[i].at)
					to_uart(i);
		}
		if (sleep_at && ktime_after(t, sleep_at) && !stuck) {
			sleep_at = 0;
			awake = frame_seen = false;
			set_cts(false);
		} else if (!awake && !hung && !wake_at && (lcr & UART_LCR_SBC)) {
			set_cts(wants_to_send() || stuck);
		}
		for (i = 0; i < ARRAY_SIZE(out); i++)
			if (out[i].n && out[i].at && ktime_after(t, out[i].at))
				to_uart(i);
		raw_spin_unlock_irqrestore(&sim_lock, flags);
		usleep_range(200, 250);
	}
	return 0;
}

/* echo HEX > parameters/notify: a frame that the modem wants to send */
static int notify_set(const char *s, const struct kernel_param *kp)
{
	unsigned long flags;
	int n = strcspn(s, "\n") / 2;
	u8 b[150];

	if (n < 1 || n > sizeof(b) || hex2bin(b, s, n))
		return -EINVAL;
	raw_spin_lock_irqsave(&sim_lock, flags);
	queue_out(b, n, 0);
	raw_spin_unlock_irqrestore(&sim_lock, flags);
	return 0;
}
static const struct kernel_param_ops notify_ops = { .set = notify_set };
module_param_cb(notify, &notify_ops, NULL, 0200);

/* does the driver keep the phone out of STOP mode? */
static int qos_get(char *buf, const struct kernel_param *kp)
{
	struct db2001_modem *m = platform_get_drvdata(sim_pdev);

	return sysfs_emit(buf, "%d\n", cpu_latency_qos_request_active(&m->qos));
}
static const struct kernel_param_ops qos_ops = { .get = qos_get };
module_param_cb(qos, &qos_ops, NULL, 0444);

static int cts_get(struct gpio_chip *gc, unsigned int offset)
{
	return !READ_ONCE(cts_low);
}

static int cts_direction(struct gpio_chip *gc, unsigned int offset)
{
	return 0;
}

static struct gpio_chip sim_gpio = {
	.label = "simmodem", .owner = THIS_MODULE, .base = -1, .ngpio = 1,
	.get = cts_get, .direction_input = cts_direction,
};
static struct gpiod_lookup_table sim_lookup = {
	.dev_id = "db2001-modem",
	.table = { GPIO_LOOKUP("simmodem", 0, "cts", GPIO_ACTIVE_LOW), { } },
};

static int __init sim_init(void)
{
	struct resource res[3];
	int ret;

	sim_irqs = irq_domain_create_sim(NULL, 2);
	if (IS_ERR(sim_irqs))
		return PTR_ERR(sim_irqs);
	uart_irq = irq_create_mapping(sim_irqs, 0);
	cts_irq = irq_create_mapping(sim_irqs, 1);
	ret = gpiochip_add_data(&sim_gpio, NULL);
	if (ret)
		return ret;
	gpiod_add_lookup_table(&sim_lookup);
	res[0] = (struct resource)DEFINE_RES_MEM(0x40080000, 0x1000);
	res[1] = (struct resource)DEFINE_RES_IRQ(uart_irq);
	res[2] = (struct resource)DEFINE_RES_IRQ(cts_irq);
	sim_pdev = platform_device_register_simple("db2001-modem", PLATFORM_DEVID_NONE, res, 3);
	if (IS_ERR(sim_pdev))
		return PTR_ERR(sim_pdev);
	ret = platform_driver_register(&db2001_driver);
	if (ret)
		return ret;
	if (!platform_get_drvdata(sim_pdev))
		return -ENODEV;
	sim_task = kthread_run(sim_thread, NULL, "simmodem");
	sched_set_fifo(sim_task);
	return PTR_ERR_OR_ZERO(sim_task);
}
module_init(sim_init);	/* the machine is thrown away after the test: no exit */
