// SPDX-License-Identifier: GPL-2.0-only
/*
 * AES-128 in the crypto block (MCP) of the Realtek RTD1295. Not loaded by default.
 * Registers and the job descriptor come from Realtek's GPL driver, drivers/soc/realtek/rtd129x/rtk_mcp.c, (C) 2017 Realtek.
 *
 * The processor's own AES instructions are much faster, so the ciphers have names that nothing picks by accident:
 * "rtd1295-ecb-aes" and "rtd1295-cbc-aes" (AF_ALG, or capi: in dm-crypt). Keys of 128 bits only.
 */
#include <crypto/aes.h>
#include <crypto/internal/skcipher.h>
#include <crypto/scatterwalk.h>
#include <linux/dma-mapping.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>
#include "rtd1295-block.h"

#define MCP_BASE	0x98015000
#define MCP_CTRL	0x100
#define  CTRL_SET	BIT(0)	/* 1 = set the bits given, 0 = clear them */
#define  CTRL_GO	BIT(1)
#define MCP_STATUS	0x104
#define  STATUS_EMPTY	BIT(1)
#define  STATUS_ERROR	BIT(2)
#define  STATUS_COMPARE	BIT(3)
#define MCP_EN		0x108
#define MCP_RING	0x10c	/* start, end, read and write pointer of the ring of descriptors */
#define MCP_DES_COUNT	0x134
#define MODE_AES	0x05
#define MODE_ENC	BIT(5)
#define MODE_CBC	BIT(6)
#define CHUNK		SZ_64K

struct mcp_desc {
	u32 flags, key[6], iv[4], in, out, len;
};

static struct {
	struct device *dev;
	void __iomem *r;
	struct clk *clk;
	struct mcp_desc *desc;	/* two: the ring must not be full */
	void *buf;
	dma_addr_t desc_dma, buf_dma;
	struct crypto_queue queue;
	spinlock_t lock;
	struct work_struct work;
	struct workqueue_struct *wq;
} mcp;

struct mcp_ctx { u32 key[4]; };
struct mcp_req { u32 flags; };

static int mcp_run(u32 flags, const u32 *key, const u8 *iv, unsigned int len)
{
	struct mcp_desc *d = mcp.desc;
	int i, ret;
	u32 v;

	memset(d, 0, sizeof(*d));
	d->flags = flags;
	for (i = 0; i < 4; i++) {
		d->key[i] = key[i];
		d->iv[i] = iv ? get_unaligned_be32(iv + i * 4) : 0;
	}
	d->in = d->out = mcp.buf_dma;
	d->len = len;
	writel(mcp.desc_dma, mcp.r + MCP_RING);
	writel(mcp.desc_dma + 2 * sizeof(*d), mcp.r + MCP_RING + 4);
	writel(mcp.desc_dma, mcp.r + MCP_RING + 8);
	writel(mcp.desc_dma + sizeof(*d), mcp.r + MCP_RING + 12);
	writel(0, mcp.r + MCP_DES_COUNT);
	writel(0xfe, mcp.r + MCP_EN);		/* no interrupts */
	writel(0xfe, mcp.r + MCP_STATUS);
	writel(CTRL_GO | CTRL_SET, mcp.r + MCP_CTRL);
	ret = readl_poll_timeout(mcp.r + MCP_STATUS, v, v & (STATUS_EMPTY | STATUS_ERROR), 20, 200000);
	if (!ret && v & 0xfe & ~(STATUS_EMPTY | STATUS_COMPARE))
		ret = -EIO;
	writel(CTRL_GO, mcp.r + MCP_CTRL);	/* stop */
	writel(0xfe, mcp.r + MCP_STATUS);
	if (ret)
		dev_err(mcp.dev, "job of %u bytes failed: %d, status %#x\n", len, ret, v);
	return ret;
}

static int mcp_do(struct skcipher_request *req)
{
	struct mcp_ctx *ctx = crypto_skcipher_ctx(crypto_skcipher_reqtfm(req));
	u32 flags = ((struct mcp_req *)skcipher_request_ctx(req))->flags;
	unsigned int off, n;
	u8 next[AES_BLOCK_SIZE];
	int ret = 0;

	for (off = 0; off < req->cryptlen && !ret; off += n) {
		n = min_t(unsigned int, req->cryptlen - off, CHUNK);
		scatterwalk_map_and_copy(mcp.buf, req->src, off, n, 0);
		if (flags & MODE_CBC && !(flags & MODE_ENC))
			memcpy(next, mcp.buf + n - AES_BLOCK_SIZE, AES_BLOCK_SIZE);
		ret = mcp_run(flags, ctx->key, flags & MODE_CBC ? req->iv : NULL, n);
		if (ret)
			break;
		if (flags & MODE_CBC && flags & MODE_ENC)
			memcpy(next, mcp.buf + n - AES_BLOCK_SIZE, AES_BLOCK_SIZE);
		if (flags & MODE_CBC)
			memcpy(req->iv, next, AES_BLOCK_SIZE);
		scatterwalk_map_and_copy(mcp.buf, req->dst, off, n, 1);
	}
	return ret;
}

static void mcp_work(struct work_struct *w)
{
	struct crypto_async_request *a, *back;
	int ret;

	for (;;) {
		spin_lock_bh(&mcp.lock);
		back = crypto_get_backlog(&mcp.queue);
		a = crypto_dequeue_request(&mcp.queue);
		spin_unlock_bh(&mcp.lock);
		if (!a)
			return;
		ret = mcp_do(skcipher_request_cast(a));
		local_bh_disable();
		if (back)
			crypto_request_complete(back, -EINPROGRESS);
		crypto_request_complete(a, ret);
		local_bh_enable();
	}
}

static int mcp_enqueue(struct skcipher_request *req, u32 flags)
{
	int ret;

	if (req->cryptlen % AES_BLOCK_SIZE)
		return -EINVAL;
	if (!req->cryptlen)
		return 0;
	((struct mcp_req *)skcipher_request_ctx(req))->flags = MODE_AES | flags;
	spin_lock_bh(&mcp.lock);
	ret = crypto_enqueue_request(&mcp.queue, &req->base);
	spin_unlock_bh(&mcp.lock);
	queue_work(mcp.wq, &mcp.work);
	return ret;
}

static int ecb_enc(struct skcipher_request *r) { return mcp_enqueue(r, MODE_ENC); }
static int ecb_dec(struct skcipher_request *r) { return mcp_enqueue(r, 0); }
static int cbc_enc(struct skcipher_request *r) { return mcp_enqueue(r, MODE_CBC | MODE_ENC); }
static int cbc_dec(struct skcipher_request *r) { return mcp_enqueue(r, MODE_CBC); }

static int mcp_setkey(struct crypto_skcipher *tfm, const u8 *key, unsigned int len)
{
	struct mcp_ctx *ctx = crypto_skcipher_ctx(tfm);
	int i;

	for (i = 0; i < 4; i++)
		ctx->key[i] = get_unaligned_be32(key + i * 4);
	return 0;
}

static int mcp_tfm(struct crypto_skcipher *tfm)
{
	crypto_skcipher_set_reqsize(tfm, sizeof(struct mcp_req));
	return 0;
}

#define CIPHER(alg_name, iv, e, d) {					\
	.base.cra_name = alg_name, .base.cra_driver_name = alg_name,		\
	.base.cra_priority = 1, .base.cra_flags = CRYPTO_ALG_ASYNC,	\
	.base.cra_blocksize = AES_BLOCK_SIZE,				\
	.base.cra_ctxsize = sizeof(struct mcp_ctx), .base.cra_module = THIS_MODULE,	\
	.min_keysize = 16, .max_keysize = 16, .ivsize = iv,		\
	.setkey = mcp_setkey, .init = mcp_tfm, .encrypt = e, .decrypt = d }
static struct skcipher_alg algs[] = {
	CIPHER("rtd1295-ecb-aes", 0, ecb_enc, ecb_dec),
	CIPHER("rtd1295-cbc-aes", AES_BLOCK_SIZE, cbc_enc, cbc_dec),
};

/* the examples of NIST SP 800-38A, F.1.1 and F.2.1: the driver refuses to load when the block counts them wrong */
static int mcp_check(void)
{
	static const u32 key[4] = { 0x2b7e1516, 0x28aed2a6, 0xabf71588, 0x09cf4f3c };
	static const u8 in[16] = { 0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a };
	static const u8 iv[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };
	static const u8 ecb[16] = { 0x3a, 0xd7, 0x7b, 0xb4, 0x0d, 0x7a, 0x36, 0x60, 0xa8, 0x9e, 0xca, 0xf3, 0x24, 0x66, 0xef, 0x97 };
	static const u8 cbc[16] = { 0x76, 0x49, 0xab, 0xac, 0x81, 0x19, 0xb2, 0x46, 0xce, 0xe9, 0x8e, 0x9b, 0x12, 0xe9, 0x19, 0x7d };
	int ret;

	memcpy(mcp.buf, in, 16);
	ret = mcp_run(MODE_AES | MODE_ENC, key, NULL, 16);
	if (ret || memcmp(mcp.buf, ecb, 16)) {
		dev_err(mcp.dev, "AES-ECB check failed (%d): %*ph\n", ret, 16, mcp.buf);
		return ret ?: -EIO;
	}
	memcpy(mcp.buf, in, 16);
	ret = mcp_run(MODE_AES | MODE_ENC | MODE_CBC, key, iv, 16);
	if (ret || memcmp(mcp.buf, cbc, 16)) {
		dev_err(mcp.dev, "AES-CBC check failed (%d): %*ph\n", ret, 16, mcp.buf);
		return ret ?: -EIO;
	}
	return 0;
}

static void mcp_off(void *unused)
{
	writel(CTRL_GO, mcp.r + MCP_CTRL);
	clk_disable_unprepare(mcp.clk);
	clk_put(mcp.clk);
}

static void mcp_wq_free(void *unused) { destroy_workqueue(mcp.wq); }

static int mcp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	int ret;

	mcp.dev = dev;
	ret = dma_coerce_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;
	mcp.r = devm_ioremap(dev, MCP_BASE, 0x1000);
	mcp.desc = dmam_alloc_coherent(dev, 2 * sizeof(*mcp.desc), &mcp.desc_dma, GFP_KERNEL);
	mcp.buf = dmam_alloc_coherent(dev, CHUNK, &mcp.buf_dma, GFP_KERNEL);
	if (!mcp.r || !mcp.desc || !mcp.buf)
		return -ENOMEM;
	mcp.clk = rtd_clock(19);
	if (IS_ERR(mcp.clk))
		return dev_err_probe(dev, PTR_ERR(mcp.clk), "no clock (is rtd1295-ve loaded?)\n");
	ret = clk_prepare_enable(mcp.clk);
	if (ret) {
		clk_put(mcp.clk);
		return ret;
	}
	ret = rtd_set_bits(CRT_RST1, BIT(25));
	usleep_range(100, 200);
	ret = ret ?: devm_add_action_or_reset(dev, mcp_off, NULL);
	if (ret)
		return ret;
	spin_lock_init(&mcp.lock);
	crypto_init_queue(&mcp.queue, 32);
	INIT_WORK(&mcp.work, mcp_work);
	mcp.wq = alloc_ordered_workqueue("rtd1295-mcp", 0);
	if (!mcp.wq)
		return -ENOMEM;
	ret = devm_add_action_or_reset(dev, mcp_wq_free, NULL) ?: mcp_check();
	return ret ?: crypto_register_skciphers(algs, ARRAY_SIZE(algs));
}

static void mcp_remove(struct platform_device *pdev) { crypto_unregister_skciphers(algs, ARRAY_SIZE(algs)); }

static struct platform_driver drv = { .remove = mcp_remove, .driver.name = "rtd1295-mcp" };
static struct platform_device *pdev;

static int __init mcp_init(void)
{
	if (!of_machine_is_compatible("realtek,rtd1295"))
		return -ENODEV;
	pdev = platform_create_bundle(&drv, mcp_probe, NULL, 0, NULL, 0);
	return PTR_ERR_OR_ZERO(pdev);
}

static void __exit mcp_exit(void)
{
	platform_device_unregister(pdev);
	platform_driver_unregister(&drv);
}
module_init(mcp_init);
module_exit(mcp_exit);
MODULE_DESCRIPTION("Realtek RTD1295 AES-128 in the crypto block (MCP)");
MODULE_LICENSE("GPL");
MODULE_SOFTDEP("pre: rtd1295-ve");
