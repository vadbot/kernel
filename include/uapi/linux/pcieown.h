/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * pcieown: userspace access to FPGA PCIe endpoints (BARs, DMA memory, MSI).
 * drivers/misc/pcieown/README describes the interface.
 */
#ifndef _UAPI_LINUX_PCIEOWN_H
#define _UAPI_LINUX_PCIEOWN_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define PCIEOWN_IOC_MAGIC		0xB9

/* mmap offsets */
#define PCIEOWN_MMAP_IDX_SHIFT		40
#define PCIEOWN_MMAP_WC			(1ULL << 39)
#define PCIEOWN_MMAP_BAR(n)		((__u64)(n) << PCIEOWN_MMAP_IDX_SHIFT)

/* struct pcieown_bar.flags */
#define PCIEOWN_BAR_MEM			(1 << 0)
#define PCIEOWN_BAR_64			(1 << 1)
#define PCIEOWN_BAR_PREFETCH		(1 << 2)
#define PCIEOWN_BAR_WC			(1 << 3)	/* may be mapped WC */

struct pcieown_bar {
	__u64 size;
	__u32 flags;
	__u32 __pad;
};

/* struct pcieown_info.flags */
#define PCIEOWN_INFO_MASTER		(1 << 0)	/* bus mastering on */
#define PCIEOWN_INFO_FROZEN		(1 << 1)	/* link down or in reset */

/* struct pcieown_info.irq_type */
#define PCIEOWN_IRQ_NONE		0
#define PCIEOWN_IRQ_MSI			1
#define PCIEOWN_IRQ_MSIX		2

struct pcieown_info {
	__u32 flags;
	__u32 generation;
	__u16 vendor;
	__u16 device;
	__u16 subvendor;
	__u16 subdevice;
	__u32 class_rev;		/* class << 8 | revision */
	__u16 mps;			/* bytes */
	__u16 mrrs;			/* bytes */
	__u8 link_speed;		/* 1 = 2.5 GT/s, 2 = 5 GT/s, ... */
	__u8 link_width;
	__u8 irq_type;
	__u8 __pad0;
	__u32 nvec;
	__u32 dma_bits;
	__u32 __pad1;
	__u64 dsn;			/* Device Serial Number, 0 if none */
	struct pcieown_bar bar[6];
};

/* struct pcieown_buf.kind */
#define PCIEOWN_BUF_COHERENT		1
#define PCIEOWN_BUF_CACHED		2
#define PCIEOWN_BUF_USER		3
#define PCIEOWN_BUF_DMABUF		4

/* struct pcieown_buf.flags */
#define PCIEOWN_BUF_CONTIG		(1 << 0)	/* CACHED: one segment */
#define PCIEOWN_BUF_READONLY		(1 << 1)	/* USER: card only reads */

struct pcieown_buf {
	__u32 kind;
	__u32 flags;
	__u64 size;			/* in; out for DMABUF */
	__u64 uaddr;			/* USER */
	__s32 fd;			/* DMABUF */
	__u32 handle;			/* out */
	__u32 nseg;			/* out */
	__u32 __pad;
	__u64 dma;			/* out: the first segment's bus address */
	__u64 mmap_offset;		/* out: COHERENT and CACHED, else 0 */
};

struct pcieown_seg {
	__u64 dma;
	__u64 len;
};

struct pcieown_segs {
	__u32 handle;
	__u32 first;
	__u32 count;			/* in: room in segs; out: filled */
	__u32 __pad;
	__u64 segs;			/* struct pcieown_seg * */
};

/* struct pcieown_sync.dir */
#define PCIEOWN_SYNC_TO_DEVICE		1	/* CPU wrote: clean */
#define PCIEOWN_SYNC_FROM_DEVICE	2	/* card wrote: invalidate */

struct pcieown_sync {
	__u32 handle;
	__u32 dir;
	__u64 offset;
	__u64 len;			/* 0: to the end */
};

/* struct pcieown_free.flags */
#define PCIEOWN_FREE_QUIESCE		(1 << 0)

struct pcieown_free {
	__u32 handle;
	__u32 flags;
};

struct pcieown_irq_set {
	__u32 first;
	__u32 count;
	__u64 fds;			/* __s32 *, -1 detaches */
};

/* struct pcieown_event.type, read() from the device */
#define PCIEOWN_EV_IRQ			1	/* index: vector, count: total */
#define PCIEOWN_EV_DOWN			2	/* index: generation */
#define PCIEOWN_EV_UP			3	/* index: generation */
#define PCIEOWN_EV_GONE			4

struct pcieown_event {
	__u32 type;
	__u32 index;
	__u64 count;
};

#define PCIEOWN_INFO		_IOR(PCIEOWN_IOC_MAGIC, 0x00, struct pcieown_info)
#define PCIEOWN_ENABLE		_IO(PCIEOWN_IOC_MAGIC, 0x01)
#define PCIEOWN_QUIESCE		_IO(PCIEOWN_IOC_MAGIC, 0x02)
#define PCIEOWN_RESET		_IO(PCIEOWN_IOC_MAGIC, 0x03)
#define PCIEOWN_IRQ_SET		_IOW(PCIEOWN_IOC_MAGIC, 0x04, struct pcieown_irq_set)
#define PCIEOWN_BUF_NEW		_IOWR(PCIEOWN_IOC_MAGIC, 0x10, struct pcieown_buf)
#define PCIEOWN_BUF_SEGS	_IOWR(PCIEOWN_IOC_MAGIC, 0x11, struct pcieown_segs)
#define PCIEOWN_BUF_SYNC	_IOW(PCIEOWN_IOC_MAGIC, 0x12, struct pcieown_sync)
#define PCIEOWN_BUF_FREE	_IOW(PCIEOWN_IOC_MAGIC, 0x13, struct pcieown_free)

#endif /* _UAPI_LINUX_PCIEOWN_H */
