// SPDX-License-Identifier: GPL-2.0-only
/*
 * HDMI-CEC controller of the Realtek RTD1295 (the one next to the HDMI output, "cec0"). Not loaded by default.
 * Registers and bus timings come from Realtek's GPL kernel, drivers/media/platform/rtk_cec.
 *
 * The kernel has no HDMI driver for this chip, so nobody can tell the physical address: a program sets it,
 * for example cec-ctl --playback --phys-addr 1.0.0.0
 */
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <media/cec.h>
#include "rtd1295-block.h"

#define CEC_BASE	0x98037800
#define CEC_WRAPPER	0x98037500	/* interrupt enable of the CBUS wrapper */
#define CEC_SPI		26

#define CR0		0x00
#define  CR0_ON		(1u << 30)
#define  CR0_LA(x)	((x) << 24)
#define  CR0_DIV	(25 << 16 | 255 << 8)
#define  CR0_UNREG_ACK	BIT(7)
#define RTCR0		0x04
#define  RTCR0_PAD	(BIT(17) | BIT(16))
#define RXCR0		0x08
#define TXCR0		0x0c
#define  XCR0_BROADCAST	BIT(31)		/* receiver */
#define  XCR0_ADDR_EN	BIT(20)		/* transmitter: take our address from bits 19:16 */
#define  XCR0_EN	BIT(15)
#define  XCR0_RST	BIT(14)
#define  XCR0_INT_EN	BIT(12)
#define  XCR0_EOM	BIT(7)
#define  XCR0_INT	BIT(6)
#define  XCR0_CNT	0x1f
#define FIFOCR		0x10
#define  FIFO_TX_ADD	BIT(6)
#define  FIFO_RX_SUB	BIT(5)
#define TXD(i)		(0x14 + (i) * 4)
#define RXD(i)		(0x24 + (i) * 4)
#define RXTCR0		0x34
#define TXTCR0		0x38
#define TXTCR1		0x3c
#define OPCODE_EN	0xcc
#define PADCR		0xd0
#define  PADCR_INIT	(BIT(8) | BIT(5) | 0x17)	/* interrupt on receive, pull-up on, its resistor */
#define WRAP_INT	(BIT(17) | BIT(16))

struct rtd_cec {
	void __iomem *r, *wrap;
	struct cec_adapter *adap;
	int irq;
	u8 la, tx_status, rx_ready;
	struct cec_msg rx;
	spinlock_t lock;
};

static void rx_restart(struct rtd_cec *c)
{
	writel(XCR0_RST | XCR0_INT, c->r + RXCR0);
	writel(0, c->r + RXCR0);
	writel(XCR0_EN | XCR0_INT_EN, c->r + RXCR0);
}

static void tx_reset(struct rtd_cec *c)
{
	writel(XCR0_RST | XCR0_INT, c->r + TXCR0);
	writel(0, c->r + TXCR0);
}

static irqreturn_t rtd_cec_irq(int irq, void *data)
{
	struct rtd_cec *c = data;
	irqreturn_t ret = IRQ_NONE;
	u32 v, d = 0;
	int i, n;

	spin_lock(&c->lock);
	v = readl(c->r + TXCR0);
	if (v & XCR0_INT) {
		writel(v, c->r + TXCR0);	/* write 1 to clear */
		if (!(v & XCR0_EN))
			c->tx_status = v & XCR0_EOM ? CEC_TX_STATUS_OK : CEC_TX_STATUS_NACK | CEC_TX_STATUS_MAX_RETRIES;
		ret = c->tx_status ? IRQ_WAKE_THREAD : IRQ_HANDLED;
	}
	v = readl(c->r + RXCR0);
	if (v & XCR0_INT) {
		n = min_t(int, v & XCR0_CNT, CEC_MAX_MSG_SIZE - 1);
		if (v & XCR0_EOM && !c->rx_ready) {
			c->rx.msg[0] = (v >> 8 & 0xf) << 4 | (v & XCR0_BROADCAST ? 0xf : c->la);
			for (i = 0; i < n; i++) {
				if (!(i & 3))
					d = readl(c->r + RXD(i / 4));
				c->rx.msg[1 + i] = d >> (24 - (i & 3) * 8);
			}
			c->rx.len = 1 + n;
			c->rx_ready = 1;
		}
		rx_restart(c);
		if (c->rx_ready)
			ret = IRQ_WAKE_THREAD;
		else if (ret == IRQ_NONE)
			ret = IRQ_HANDLED;
	}
	spin_unlock(&c->lock);
	return ret;
}

static irqreturn_t rtd_cec_thread(int irq, void *data)
{
	struct rtd_cec *c = data;
	struct cec_msg m;
	u8 st, rx;

	spin_lock_irq(&c->lock);
	st = c->tx_status;
	c->tx_status = 0;
	rx = c->rx_ready;
	if (rx)
		m = c->rx;
	c->rx_ready = 0;
	spin_unlock_irq(&c->lock);
	if (st)
		cec_transmit_done(c->adap, st, 0, st & CEC_TX_STATUS_NACK ? 1 : 0, 0, 0);
	if (rx)
		cec_received_msg(c->adap, &m);
	return IRQ_HANDLED;
}

static int rtd_cec_enable(struct cec_adapter *adap, bool on)
{
	struct rtd_cec *c = cec_get_drvdata(adap);

	if (!on) {
		disable_irq(c->irq);
		writel(readl(c->wrap) & ~WRAP_INT, c->wrap);
		writel(0, c->r + RXCR0);
		tx_reset(c);
		writel(CR0_LA(0xf), c->r + CR0);
		return 0;
	}
	c->la = 0xf;
	c->tx_status = c->rx_ready = 0;
	tx_reset(c);
	/* bit times in steps of 25 us, Realtek's values */
	writel(0x1a << 16 | 0x23 << 8 | 0x22, c->r + TXTCR1);
	writel(0x93 << 8 | 0x20, c->r + TXTCR0);
	writel(0x8c << 24 | 0xc1 << 16 | 0x2a << 8 | 0x52, c->r + RXTCR0);
	writel(CR0_ON | CR0_LA(0xf) | CR0_DIV | CR0_UNREG_ACK, c->r + CR0);
	writel(RTCR0_PAD | 2, c->r + RTCR0);	/* two repeats by hardware */
	writel(0, c->r + OPCODE_EN);
	writel(PADCR_INIT, c->r + PADCR);
	rx_restart(c);
	writel(readl(c->wrap) | WRAP_INT, c->wrap);
	enable_irq(c->irq);
	return 0;
}

static int rtd_cec_log_addr(struct cec_adapter *adap, u8 la)
{
	struct rtd_cec *c = cec_get_drvdata(adap);

	c->la = la == CEC_LOG_ADDR_INVALID ? 0xf : la;
	writel(CR0_ON | CR0_LA((u32)c->la) | CR0_DIV | CR0_UNREG_ACK, c->r + CR0);
	return 0;
}

static int rtd_cec_transmit(struct cec_adapter *adap, u8 attempts, u32 free_time, struct cec_msg *msg)
{
	struct rtd_cec *c = cec_get_drvdata(adap);
	int i, j, n = msg->len - 1;
	unsigned long f;
	u32 d;

	spin_lock_irqsave(&c->lock, f);
	tx_reset(c);
	for (i = 0; i < n; i += 4) {
		for (d = 0, j = 0; j < 4 && i + j < n; j++)
			d |= (u32)msg->msg[1 + i + j] << (24 - j * 8);
		writel(d, c->r + TXD(i / 4));
	}
	if (n)
		writel(FIFO_TX_ADD | n, c->r + FIFOCR);
	writel(XCR0_ADDR_EN | (u32)(msg->msg[0] >> 4) << 16 | (msg->msg[0] & 0xf) << 8 | XCR0_EN | XCR0_INT_EN, c->r + TXCR0);
	spin_unlock_irqrestore(&c->lock, f);
	return 0;
}

static const struct cec_adap_ops rtd_cec_ops = {
	.adap_enable = rtd_cec_enable, .adap_log_addr = rtd_cec_log_addr, .adap_transmit = rtd_cec_transmit,
};

static int rtd_cec_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct rtd_cec *c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	int ret;

	if (!c)
		return -ENOMEM;
	spin_lock_init(&c->lock);
	/* ISO block: clocks CBUSRX, CBUSTX, CBUS, CBUS_OSC; resets CBUSTX, CBUSRX, CBUS */
	ret = rtd_set_bits(ISO_CLK, GENMASK(6, 3)) ?: rtd_set_bits(ISO_RST, BIT(5) | BIT(6) | BIT(13));
	if (ret)
		return ret;
	c->r = devm_ioremap(dev, CEC_BASE, 0xe0);
	c->wrap = devm_ioremap(dev, CEC_WRAPPER, 4);
	if (!c->r || !c->wrap)
		return -ENOMEM;
	c->irq = rtd_irq(-1, CEC_SPI);
	if (!c->irq)
		return dev_err_probe(dev, -ENXIO, "no interrupt\n");
	c->adap = cec_allocate_adapter(&rtd_cec_ops, c, "rtd1295-cec", CEC_CAP_DEFAULTS | CEC_CAP_PHYS_ADDR, 1);
	if (IS_ERR(c->adap))
		return PTR_ERR(c->adap);
	ret = devm_request_threaded_irq(dev, c->irq, rtd_cec_irq, rtd_cec_thread, IRQF_NO_AUTOEN, "rtd1295-cec", c);
	if (!ret)
		ret = cec_register_adapter(c->adap, dev);
	if (ret)
		cec_delete_adapter(c->adap);
	platform_set_drvdata(pdev, c);
	return ret;
}

static void rtd_cec_remove(struct platform_device *pdev)
{
	struct rtd_cec *c = platform_get_drvdata(pdev);

	cec_unregister_adapter(c->adap);
}

static struct platform_driver drv = { .probe = rtd_cec_probe, .remove = rtd_cec_remove, .driver.name = "rtd1295-cec" };
static struct platform_device *pdev;

static int __init rtd_cec_init(void)
{
	if (!of_machine_is_compatible("realtek,rtd1295"))
		return -ENODEV;
	pdev = platform_create_bundle(&drv, rtd_cec_probe, NULL, 0, NULL, 0);
	return PTR_ERR_OR_ZERO(pdev);
}

static void __exit rtd_cec_exit(void)
{
	platform_device_unregister(pdev);
	platform_driver_unregister(&drv);
}
module_init(rtd_cec_init);
module_exit(rtd_cec_exit);
MODULE_DESCRIPTION("Realtek RTD1295 HDMI-CEC controller");
MODULE_LICENSE("GPL");
