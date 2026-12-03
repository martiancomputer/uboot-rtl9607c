// SPDX-License-Identifier: GPL-2.0+
/* Polled LUNA GMAC; tested after direct Bismarck and stock U-Boot handoff. */
#include <cpu_func.h>
#include <dm.h>
#include <net.h>
#include <asm/io.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <linux/unaligned/be_byteshift.h>

#define GMAC 0xb8012000
#define SWITCH 0xbb000000
#define SOC_READY 0xb8000044
#define RX_COUNT CONFIG_PHOEBUS_GMAC_RX_DESCRIPTORS
#define TX_COUNT 2
#define BUFFER_SIZE 1536
#define RX_SHIFT 2
#define FRAME_MAX 1518
#define OWN BIT(31)
#define EOR BIT(30)
#define FIRST BIT(29)
#define LAST BIT(28)
#define TX_ENABLE (BIT(23) | FIRST | LAST)

#define MAC8(off) ((volatile u8 *)(GMAC + (off)))
#define MAC16(off) ((volatile u16 *)(GMAC + (off)))
#define MAC32(off) ((volatile u32 *)(GMAC + (off)))
#define SW(off) ((volatile u32 *)(SWITCH + (off)))

struct luna_rx_desc {
	u32 status, address, tag, reserved;
};

struct luna_tx_desc {
	u32 status, address, tag, reserved[2];
};

struct luna_dma {
	struct luna_rx_desc rx[RX_COUNT] __aligned(256);
	struct luna_tx_desc tx[TX_COUNT] __aligned(256);
	u8 rxbuf[RX_COUNT][BUFFER_SIZE];
	u8 txbuf[TX_COUNT][BUFFER_SIZE];
} __aligned(256);

static struct luna_dma dma_storage;

struct luna_priv {
	volatile struct luna_dma *dma;
	unsigned int rx, tx;
	bool borrowed;
	u32 received, malformed, rx_status;
};

static int luna_switch_up(void)
{
	u32 value, disabled;
	int port, error;

	error = read_poll_timeout(__raw_readl, value, value & BIT(1),
				  10, 100000, (void *)SOC_READY);
	if (error)
		return error;
	disabled = (*SW(0x23024) >> 1) & 0x1f;
	*SW(0x4c) = (*SW(0x4c) & ~(0x1f << 10)) | (disabled << 10);
	*SW(0x114) = 1;
	*SW(0x1f0) = 0x96;
	*SW(0x25c) = 0xffff;
	for (port = 0; port < 5; port++) {
		if (disabled & BIT(port))
			continue;
		error = read_poll_timeout(__raw_readl, value, !(value & BIT(16)),
					  10, 100000, SW(0x8));
		if (error)
			return error;
		*SW(0) = 0x1140;
		*SW(4) = 0x60a400 | (port << 16);
	}
	/* The final MDIO transaction has no following iteration to wait for it. */
	error = read_poll_timeout(__raw_readl, value, !(value & BIT(16)),
				  10, 100000, SW(0x8));
	if (error)
		return error;
	*SW(0x114) = 1;
	*(volatile u32 *)SOC_READY |= BIT(0);
	return 0;
}

static void luna_stop(struct udevice *dev)
{
	struct luna_priv *priv = dev_get_priv(dev);

	if (priv->received || priv->malformed)
		printf("GMAC RX %u malformed %u status 0x%04x\n",
		       priv->received, priv->malformed, priv->rx_status);
	priv->received = priv->malformed = priv->rx_status = 0;
	*MAC32(0x1434) = 0;
	*MAC32(0x1438) = 0;
	*MAC16(0x3c) = 0;
}

static int luna_start(struct udevice *dev)
{
	struct eth_pdata *pdata = dev_get_plat(dev);
	struct luna_priv *priv = dev_get_priv(dev);
	volatile struct luna_dma *dma;
	unsigned int i;
	u8 reset;
	int error;

	BUILD_BUG_ON(RX_COUNT & (RX_COUNT - 1));
	luna_stop(dev);
	*MAC8(0x3b) = 1;
	error = read_poll_timeout(__raw_readb, reset, !(reset & 1),
				  10, 100000, MAC8(0x3b));
	if (error)
		return error;

	flush_dcache_range((ulong)&dma_storage, (ulong)(&dma_storage + 1));
	dma = (volatile void *)CKSEG1ADDR((ulong)&dma_storage);
	priv->dma = dma;
	priv->rx = 0;
	priv->tx = 0;
	priv->borrowed = false;

	for (i = 0; i < RX_COUNT; i++) {
		dma->rx[i].address = (u32)(ulong)dma->rxbuf[i];
		dma->rx[i].tag = 0;
		dma->rx[i].reserved = 0;
		dma->rx[i].status = OWN | BUFFER_SIZE |
			(i == RX_COUNT - 1 ? EOR : 0);
	}
	for (i = 0; i < TX_COUNT; i++) {
		dma->tx[i].address = (u32)(ulong)dma->txbuf[i];
		dma->tx[i].tag = 0;
		dma->tx[i].reserved[0] = 0;
		dma->tx[i].reserved[1] = 0;
		dma->tx[i].status = i == TX_COUNT - 1 ? EOR : 0;
	}
	sync();
	*MAC32(0x13f0) = (u32)(ulong)dma->rx;
	*MAC16(0x13f4) = 0;
	*MAC32(0x1300) = (u32)(ulong)dma->tx;
	*MAC16(0x1304) = 0;
	*MAC32(0) = get_unaligned_be32(pdata->enetaddr);
	*MAC32(4) = (u32)get_unaligned_be16(pdata->enetaddr + 4) << 16;
	*MAC16(0x3e) = 0xffff;
	*MAC32(0x44) = 0x0e;
	*MAC32(0x40) = 3 << 10;
	*MAC8(0x1432) = 8;
	*MAC8(0x1430) = RX_COUNT - 1;
	*MAC8(0x13f6) = RX_COUNT - 1;
	*MAC8(0x58) &= ~(BIT(7) | BIT(6));
	*MAC32(0x48) = 0x981aff04;
	*MAC32(0x50) = 0;
	*MAC32(0x1438) = 0x30010000;
	*MAC32(0x1434) = 0x400f3330;
	error = luna_switch_up();
	if (error)
		luna_stop(dev);
	return error;
}

static int luna_send(struct udevice *dev, void *packet, int length)
{
	struct luna_priv *priv = dev_get_priv(dev);
	volatile struct luna_tx_desc *desc = &priv->dma->tx[priv->tx];
	void *buffer = (void *)priv->dma->txbuf[priv->tx];
	u32 status;
	int error;

	if (length <= 0 || length > FRAME_MAX)
		return -EINVAL;
	error = read_poll_timeout(__raw_readl, status, !(status & OWN),
				  1, 100000, &desc->status);
	if (error)
		return error;
	memcpy(buffer, packet, length);
	if (length < 60) {
		memset(buffer + length, 0, 60 - length);
		length = 60;
	}
	sync();
	desc->status = (status & EOR) | OWN | TX_ENABLE | length;
	sync();
	*MAC32(0x1434) |= BIT(0);
	priv->tx = (priv->tx + 1) % TX_COUNT;
	return 0;
}

static void luna_release(struct luna_priv *priv)
{
	volatile struct luna_rx_desc *desc = &priv->dma->rx[priv->rx];

	sync();
	desc->status = (desc->status & EOR) | OWN | BUFFER_SIZE;
	priv->rx = (priv->rx + 1) % RX_COUNT;
	priv->borrowed = false;
	*MAC16(0x3e) = 0xffff;
}

static int luna_recv(struct udevice *dev, int flags, uchar **packet)
{
	struct luna_priv *priv = dev_get_priv(dev);
	u32 status = priv->dma->rx[priv->rx].status;
	unsigned int length = status & 0xfff;

	priv->rx_status |= *MAC16(0x3e);
	if (priv->borrowed || (status & OWN))
		return -EAGAIN;
	if (length < 18 || length > BUFFER_SIZE - RX_SHIFT ||
	    (status & (FIRST | LAST)) != (FIRST | LAST)) {
		priv->malformed++;
		luna_release(priv);
		return -EAGAIN;
	}
	sync();
	priv->borrowed = true;
	priv->received++;
	*packet = (uchar *)priv->dma->rxbuf[priv->rx] + RX_SHIFT;
	return length - 4;
}

static int luna_free_pkt(struct udevice *dev, uchar *packet, int length)
{
	struct luna_priv *priv = dev_get_priv(dev);

	if (priv->borrowed)
		luna_release(priv);
	return 0;
}

static const struct eth_ops luna_ops = {
	.start = luna_start,
	.stop = luna_stop,
	.send = luna_send,
	.recv = luna_recv,
	.free_pkt = luna_free_pkt,
};

static const struct udevice_id luna_ids[] = {
	{ .compatible = "realtek,rtl9607cv2-luna-gmac" },
	{}
};

U_BOOT_DRIVER(phoebus_luna_gmac) = {
	.name = "phoebus_luna_gmac",
	.id = UCLASS_ETH,
	.of_match = luna_ids,
	.ops = &luna_ops,
	.priv_auto = sizeof(struct luna_priv),
	.plat_auto = sizeof(struct eth_pdata),
};
