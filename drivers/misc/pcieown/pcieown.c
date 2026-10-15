// SPDX-License-Identifier: GPL-2.0
/*
 * pcieown: userspace access to FPGA PCIe endpoints (BARs, DMA memory, MSI).
 * See README in this directory.
 *
 * Copyright (C) 2026 Ondrej Jirman <megi@xff.cz>
 */

#include <linux/bitfield.h>
#include <linux/capability.h>
#include <linux/delay.h>
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/eventfd.h>
#include <linux/interrupt.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/poll.h>
#include <linux/rcupdate.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/xarray.h>
#include <uapi/linux/pcieown.h>

#define PO_MAX_VEC	32
#define PO_BUF_BASE	8		/* mmap index of buffer handle 0 */
#define PO_MAX_HANDLE	BIT(20)
#define PO_MAX_BUF	BIT_ULL(40)
#define PO_BAR_SPAN	((loff_t)PCI_STD_NUM_BARS << PCIEOWN_MMAP_IDX_SHIFT)
#define PO_OFF_MASK	(PCIEOWN_MMAP_WC - 1)

static bool allow_wc_any;
module_param(allow_wc_any, bool, 0644);
MODULE_PARM_DESC(allow_wc_any, "allow write-combined maps of non-prefetchable BARs");

static unsigned int dma_bits = 64;
module_param(dma_bits, uint, 0444);
MODULE_PARM_DESC(dma_bits, "DMA address bits the cards can drive (default 64)");

static DEFINE_IDA(po_ida);

struct po_dev;
struct po_file;

struct po_vec {
	struct po_dev *po;
	struct eventfd_ctx __rcu *trigger;
	struct po_file *owner;
	atomic64_t count;
	int irq;
	char name[32];
};

struct po_dev {
	struct pci_dev *pdev;
	struct kref ref;
	struct miscdevice misc;
	int id;
	u64 dsn;
	unsigned int dma_bits;
	int nvec;
	struct po_vec vec[PO_MAX_VEC];
	wait_queue_head_t wq;

	struct mutex lock;		/* everything below */
	bool gone;
	bool frozen;
	bool master;
	u32 generation;
	struct list_head files;
	struct list_head graveyard;	/* buffers waiting for a quiesce */
};

struct po_file {
	struct po_dev *po;
	struct file *file;
	struct list_head node;

	struct xarray bufs;

	struct mutex lock;		/* everything below */
	u64 seen[PO_MAX_VEC];
	u32 seen_gen;
	bool seen_gone;
};

struct po_buf {
	struct kref ref;
	struct po_dev *po;
	struct list_head node;
	u32 kind;
	u32 flags;
	size_t size;

	void *vaddr;			/* COHERENT */
	struct page *page;		/* CACHED | CONTIG */
	dma_addr_t dma;			/* COHERENT, CACHED | CONTIG */
	struct sg_table table;		/* CACHED, USER */
	struct sg_table *sgt;		/* CACHED, USER, DMABUF: the DMA map */
	struct page **pages;		/* USER */
	unsigned long npages;
	struct dma_buf *dmabuf;		/* DMABUF */
	struct dma_buf_attachment *attach;

	u32 nseg;
	struct pcieown_seg *segs;
};

static struct device *po_device(struct po_dev *po)
{
	return &po->pdev->dev;
}

static void po_release_dev(struct kref *ref)
{
	struct po_dev *po = container_of(ref, struct po_dev, ref);
	int i;

	for (i = 0; i < PO_MAX_VEC; i++) {
		struct eventfd_ctx *t = rcu_dereference_protected(po->vec[i].trigger, 1);

		if (t)
			eventfd_ctx_put(t);
	}

	ida_free(&po_ida, po->id);
	kfree(po->misc.name);
	kfree(po->misc.nodename);
	pci_dev_put(po->pdev);
	kfree(po);
}

/* ---- buffers ------------------------------------------------------------ */

static void po_free_chunks(struct po_buf *b)
{
	struct scatterlist *sg;
	int i;

	for_each_sgtable_sg(&b->table, sg, i)
		if (sg_page(sg))
			__free_pages(sg_page(sg), get_order(sg->length));
	sg_free_table(&b->table);
}

static void po_buf_release(struct kref *ref)
{
	struct po_buf *b = container_of(ref, struct po_buf, ref);
	struct po_dev *po = b->po;
	struct device *dev = po_device(po);

	switch (b->kind) {
	case PCIEOWN_BUF_COHERENT:
		dma_free_coherent(dev, b->size, b->vaddr, b->dma);
		break;
	case PCIEOWN_BUF_CACHED:
		if (b->page) {
			dma_free_pages(dev, b->size, b->page, b->dma, DMA_BIDIRECTIONAL);
		} else {
			dma_unmap_sgtable(dev, &b->table, DMA_BIDIRECTIONAL, 0);
			po_free_chunks(b);
		}
		break;
	case PCIEOWN_BUF_USER:
		dma_unmap_sgtable(dev, &b->table, DMA_BIDIRECTIONAL, 0);
		sg_free_table(&b->table);
		unpin_user_pages_dirty_lock(b->pages, b->npages,
					    !(b->flags & PCIEOWN_BUF_READONLY));
		kvfree(b->pages);
		break;
	case PCIEOWN_BUF_DMABUF:
		dma_buf_unmap_attachment_unlocked(b->attach, b->sgt, DMA_BIDIRECTIONAL);
		dma_buf_detach(b->dmabuf, b->attach);
		dma_buf_put(b->dmabuf);
		break;
	}

	kvfree(b->segs);
	kfree(b);
	kref_put(&po->ref, po_release_dev);
}

static void po_buf_put(struct po_buf *b)
{
	kref_put(&b->ref, po_buf_release);
}

static int po_segs_one(struct po_buf *b, dma_addr_t dma)
{
	b->segs = kvmalloc_array(1, sizeof(*b->segs), GFP_KERNEL);
	if (!b->segs)
		return -ENOMEM;

	b->segs[0].dma = dma;
	b->segs[0].len = b->size;
	b->nseg = 1;
	return 0;
}

/* the DMA segments of a map, neighbours merged */
static int po_segs_sgt(struct po_buf *b)
{
	struct scatterlist *sg;
	u32 n = 0;
	int i;

	b->segs = kvmalloc_array(max(b->sgt->nents, 1U), sizeof(*b->segs), GFP_KERNEL);
	if (!b->segs)
		return -ENOMEM;

	for_each_sgtable_dma_sg(b->sgt, sg, i) {
		dma_addr_t dma = sg_dma_address(sg);
		u64 len = sg_dma_len(sg);

		if (n && b->segs[n - 1].dma + b->segs[n - 1].len == dma) {
			b->segs[n - 1].len += len;
			continue;
		}

		b->segs[n].dma = dma;
		b->segs[n].len = len;
		n++;
	}

	b->nseg = n;
	return 0;
}

static int po_new_coherent(struct po_buf *b)
{
	struct device *dev = po_device(b->po);

	b->vaddr = dma_alloc_coherent(dev, b->size, &b->dma, GFP_KERNEL);
	if (!b->vaddr)
		return -ENOMEM;

	return po_segs_one(b, b->dma);
}

/* scattered cached memory, in chunks as large as the allocator gives */
static int po_new_chunks(struct po_buf *b)
{
	struct device *dev = po_device(b->po);
	unsigned int orders[] = {
		min_t(unsigned int, get_order(SZ_2M), MAX_PAGE_ORDER),
		min_t(unsigned int, get_order(SZ_64K), MAX_PAGE_ORDER),
		0,
	};
	unsigned long npages = b->size >> PAGE_SHIFT, n = 0, i;
	struct scatterlist *sg;
	struct page **chunk;
	size_t left = b->size;
	u8 *order;
	int ret;

	chunk = kvmalloc_array(npages, sizeof(*chunk), GFP_KERNEL);
	order = kvmalloc_array(npages, sizeof(*order), GFP_KERNEL);
	if (!chunk || !order) {
		ret = -ENOMEM;
		goto err_free;
	}

	while (left) {
		struct page *page = NULL;
		unsigned int k;

		for (k = 0; k < ARRAY_SIZE(orders); k++) {
			gfp_t gfp = GFP_KERNEL | __GFP_ZERO;

			if ((PAGE_SIZE << orders[k]) > left)
				continue;
			if (orders[k])
				gfp |= __GFP_NOWARN | __GFP_NORETRY;

			page = alloc_pages(gfp, orders[k]);
			if (page)
				break;
		}

		if (!page) {
			ret = -ENOMEM;
			goto err_free;
		}

		order[n] = orders[k];
		chunk[n++] = page;
		left -= PAGE_SIZE << orders[k];
	}

	ret = sg_alloc_table(&b->table, n, GFP_KERNEL);
	if (ret)
		goto err_free;

	for_each_sgtable_sg(&b->table, sg, i)
		sg_set_page(sg, chunk[i], PAGE_SIZE << order[i], 0);
	kvfree(order);
	kvfree(chunk);

	/* mapping cleans the zeroed lines, so none is written back over the card's data later */
	ret = dma_map_sgtable(dev, &b->table, DMA_BIDIRECTIONAL, 0);
	if (ret) {
		po_free_chunks(b);
		return ret;
	}

	b->sgt = &b->table;
	return po_segs_sgt(b);

err_free:
	for (i = 0; i < n; i++)
		__free_pages(chunk[i], order[i]);
	kvfree(order);
	kvfree(chunk);
	return ret;
}

static int po_new_cached(struct po_buf *b)
{
	struct device *dev = po_device(b->po);

	if (!(b->flags & PCIEOWN_BUF_CONTIG))
		return po_new_chunks(b);

	b->page = dma_alloc_pages(dev, b->size, &b->dma, DMA_BIDIRECTIONAL, GFP_KERNEL);
	if (!b->page)
		return -ENOMEM;

	/* dma_alloc_pages() zeroed it through the cache */
	dma_sync_single_for_device(dev, b->dma, b->size, DMA_BIDIRECTIONAL);
	return po_segs_one(b, b->dma);
}

static int po_new_user(struct po_buf *b, u64 uaddr)
{
	struct device *dev = po_device(b->po);
	unsigned int gup = FOLL_LONGTERM;
	unsigned long start = uaddr & PAGE_MASK, done = 0;
	unsigned int off = offset_in_page(uaddr);
	int ret;

	if (!(b->flags & PCIEOWN_BUF_READONLY))
		gup |= FOLL_WRITE;

	b->npages = DIV_ROUND_UP(off + b->size, PAGE_SIZE);
	b->pages = kvmalloc_array(b->npages, sizeof(*b->pages), GFP_KERNEL);
	if (!b->pages)
		return -ENOMEM;

	while (done < b->npages) {
		int n = min_t(unsigned long, b->npages - done, SZ_64K);

		ret = pin_user_pages_fast(start + done * PAGE_SIZE, n, gup, b->pages + done);
		if (ret <= 0) {
			ret = ret ?: -EFAULT;
			goto err_unpin;
		}
		done += ret;
	}

	ret = sg_alloc_table_from_pages_segment(&b->table, b->pages, b->npages, off,
						b->size, UINT_MAX, GFP_KERNEL);
	if (ret)
		goto err_unpin;

	ret = dma_map_sgtable(dev, &b->table, DMA_BIDIRECTIONAL, 0);
	if (ret)
		goto err_table;

	b->sgt = &b->table;
	ret = po_segs_sgt(b);
	if (ret)
		goto err_unmap;

	return 0;

err_unmap:
	dma_unmap_sgtable(dev, &b->table, DMA_BIDIRECTIONAL, 0);
err_table:
	sg_free_table(&b->table);
err_unpin:
	unpin_user_pages(b->pages, done);
	kvfree(b->pages);
	return ret;
}

static int po_new_dmabuf(struct po_buf *b, int fd)
{
	struct device *dev = po_device(b->po);
	int ret;

	b->dmabuf = dma_buf_get(fd);
	if (IS_ERR(b->dmabuf))
		return PTR_ERR(b->dmabuf);

	b->attach = dma_buf_attach(b->dmabuf, dev);
	if (IS_ERR(b->attach)) {
		ret = PTR_ERR(b->attach);
		goto err_put;
	}

	b->sgt = dma_buf_map_attachment_unlocked(b->attach, DMA_BIDIRECTIONAL);
	if (IS_ERR(b->sgt)) {
		ret = PTR_ERR(b->sgt);
		goto err_detach;
	}

	b->size = b->dmabuf->size;
	ret = po_segs_sgt(b);
	if (ret)
		goto err_unmap;

	return 0;

err_unmap:
	dma_buf_unmap_attachment_unlocked(b->attach, b->sgt, DMA_BIDIRECTIONAL);
err_detach:
	dma_buf_detach(b->dmabuf, b->attach);
err_put:
	dma_buf_put(b->dmabuf);
	return ret;
}

static struct po_buf *po_buf_get(struct po_file *pf, u32 handle)
{
	struct po_buf *b;

	xa_lock(&pf->bufs);
	b = xa_load(&pf->bufs, handle);
	if (b)
		kref_get(&b->ref);
	xa_unlock(&pf->bufs);

	return b;
}

/* ---- the card's state --------------------------------------------------- */

static int po_enable_locked(struct po_dev *po)
{
	if (po->gone)
		return -ENODEV;
	if (po->frozen)
		return -EIO;

	if (!po->master) {
		pci_set_master(po->pdev);
		po->master = true;
	}

	return 0;
}

/*
 * Bus mastering off, then a config read: its completion can't pass the card's
 * posted writes, so what the card wrote before is in memory.  The card stops
 * issuing requests within a few clocks of BME going 0; the sleep covers TLPs
 * already on their way.  Then the buffers of closed files can go.
 */
static void po_quiesce_locked(struct po_dev *po)
{
	struct po_buf *b, *tmp;
	u16 cmd;

	if (!po->gone && !po->frozen) {
		pci_clear_master(po->pdev);
		pci_read_config_word(po->pdev, PCI_COMMAND, &cmd);
		usleep_range(1000, 2000);
	}
	po->master = false;

	list_for_each_entry_safe(b, tmp, &po->graveyard, node) {
		list_del(&b->node);
		po_buf_put(b);
	}
}

/* BAR mappings go away: the next access faults with SIGBUS, not an SError */
static void po_revoke(struct po_dev *po)
{
	struct po_file *pf;

	mutex_lock(&po->lock);
	list_for_each_entry(pf, &po->files, node)
		unmap_mapping_range(pf->file->f_mapping, 0, PO_BAR_SPAN, 1);
	mutex_unlock(&po->lock);
}

static void po_down(struct po_dev *po)
{
	mutex_lock(&po->lock);
	po->frozen = true;
	po->generation++;
	mutex_unlock(&po->lock);

	po_revoke(po);
	wake_up_interruptible_all(&po->wq);
}

static void po_up(struct po_dev *po)
{
	mutex_lock(&po->lock);
	po->frozen = false;
	po->generation++;
	mutex_unlock(&po->lock);

	wake_up_interruptible_all(&po->wq);
}

/* ---- interrupts --------------------------------------------------------- */

static irqreturn_t po_irq(int irq, void *data)
{
	struct po_vec *v = data;
	struct eventfd_ctx *t;

	atomic64_inc(&v->count);

	rcu_read_lock();
	t = rcu_dereference(v->trigger);
	if (t)
		eventfd_signal(t);
	rcu_read_unlock();

	wake_up_interruptible_poll(&v->po->wq, EPOLLIN | EPOLLRDNORM);
	return IRQ_HANDLED;
}

static int po_irq_set(struct po_file *pf, void __user *arg)
{
	struct po_dev *po = pf->po;
	struct eventfd_ctx *ctx[PO_MAX_VEC] = { }, *old[PO_MAX_VEC] = { };
	struct pcieown_irq_set req;
	s32 fds[PO_MAX_VEC];
	int ret = 0, i;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.first >= PO_MAX_VEC || req.count > PO_MAX_VEC - req.first)
		return -EINVAL;
	if (copy_from_user(fds, u64_to_user_ptr(req.fds), req.count * sizeof(*fds)))
		return -EFAULT;

	for (i = 0; i < req.count; i++) {
		if (fds[i] < 0)
			continue;

		ctx[i] = eventfd_ctx_fdget(fds[i]);
		if (IS_ERR(ctx[i])) {
			ret = PTR_ERR(ctx[i]);
			ctx[i] = NULL;
			goto out;
		}
	}

	mutex_lock(&po->lock);
	if (po->gone) {
		ret = -ENODEV;
	} else if (req.first + req.count > po->nvec) {
		ret = -EINVAL;
	} else {
		for (i = 0; i < req.count; i++) {
			struct po_vec *v = &po->vec[req.first + i];

			old[i] = rcu_replace_pointer(v->trigger, ctx[i],
						     lockdep_is_held(&po->lock));
			v->owner = ctx[i] ? pf : NULL;
			ctx[i] = NULL;
		}
	}
	mutex_unlock(&po->lock);

	/* a handler may still hold an old trigger; a first one replaces none */
	for (i = 0; i < req.count; i++) {
		if (old[i]) {
			synchronize_rcu();
			break;
		}
	}
out:
	for (i = 0; i < PO_MAX_VEC; i++) {
		if (ctx[i])
			eventfd_ctx_put(ctx[i]);
		if (old[i])
			eventfd_ctx_put(old[i]);
	}
	return ret;
}

/* ---- ioctls ------------------------------------------------------------- */

static int po_info(struct po_file *pf, void __user *arg)
{
	struct po_dev *po = pf->po;
	struct pci_dev *pdev = po->pdev;
	struct pcieown_info info = { };
	u16 lnksta = 0;
	int i;

	mutex_lock(&po->lock);
	if (po->gone) {
		mutex_unlock(&po->lock);
		return -ENODEV;
	}

	info.flags = (po->master ? PCIEOWN_INFO_MASTER : 0) |
		     (po->frozen ? PCIEOWN_INFO_FROZEN : 0);
	info.generation = po->generation;
	info.vendor = pdev->vendor;
	info.device = pdev->device;
	info.subvendor = pdev->subsystem_vendor;
	info.subdevice = pdev->subsystem_device;
	info.class_rev = pdev->class << 8 | pdev->revision;

	if (!po->frozen) {
		info.mps = pcie_get_mps(pdev);
		info.mrrs = pcie_get_readrq(pdev);
		pcie_capability_read_word(pdev, PCI_EXP_LNKSTA, &lnksta);
		info.link_speed = FIELD_GET(PCI_EXP_LNKSTA_CLS, lnksta);
		info.link_width = FIELD_GET(PCI_EXP_LNKSTA_NLW, lnksta);
	}

	info.irq_type = pdev->msix_enabled ? PCIEOWN_IRQ_MSIX :
			pdev->msi_enabled ? PCIEOWN_IRQ_MSI : PCIEOWN_IRQ_NONE;
	info.nvec = po->nvec;
	info.dma_bits = po->dma_bits;
	info.dsn = po->dsn;

	for (i = 0; i < PCI_STD_NUM_BARS; i++) {
		unsigned long flags = pci_resource_flags(pdev, i);
		struct pcieown_bar *bar = &info.bar[i];

		bar->size = pci_resource_len(pdev, i);
		if (!bar->size)
			continue;
		if (flags & IORESOURCE_MEM)
			bar->flags |= PCIEOWN_BAR_MEM;
		if (flags & IORESOURCE_MEM_64)
			bar->flags |= PCIEOWN_BAR_64;
		if (flags & IORESOURCE_PREFETCH)
			bar->flags |= PCIEOWN_BAR_PREFETCH;
		if ((flags & IORESOURCE_MEM) && ((flags & IORESOURCE_PREFETCH) || allow_wc_any))
			bar->flags |= PCIEOWN_BAR_WC;
	}
	mutex_unlock(&po->lock);

	return copy_to_user(arg, &info, sizeof(info)) ? -EFAULT : 0;
}

static int po_buf_new(struct po_file *pf, void __user *arg)
{
	struct po_dev *po = pf->po;
	struct pcieown_buf req;
	struct po_buf *b;
	u32 handle;
	int ret;

	if (!capable(CAP_SYS_RAWIO))
		return -EPERM;
	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.flags & ~(PCIEOWN_BUF_CONTIG | PCIEOWN_BUF_READONLY))
		return -EINVAL;
	if (req.kind != PCIEOWN_BUF_DMABUF && (!req.size || req.size > PO_MAX_BUF))
		return -EINVAL;

	b = kzalloc_obj(struct po_buf);
	if (!b)
		return -ENOMEM;

	kref_init(&b->ref);
	INIT_LIST_HEAD(&b->node);
	b->po = po;
	b->kind = req.kind;
	b->flags = req.flags;

	switch (req.kind) {
	case PCIEOWN_BUF_COHERENT:
		b->size = PAGE_ALIGN(req.size);
		ret = po_new_coherent(b);
		break;
	case PCIEOWN_BUF_CACHED:
		b->size = PAGE_ALIGN(req.size);
		ret = po_new_cached(b);
		break;
	case PCIEOWN_BUF_USER:
		b->size = req.size;
		ret = po_new_user(b, req.uaddr);
		break;
	case PCIEOWN_BUF_DMABUF:
		ret = po_new_dmabuf(b, req.fd);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	if (ret) {
		kfree(b);
		return ret;
	}

	/* from here the buffer holds the card */
	kref_get(&po->ref);

	mutex_lock(&po->lock);
	ret = po_enable_locked(po);
	mutex_unlock(&po->lock);
	if (ret)
		goto err_put;

	ret = xa_alloc(&pf->bufs, &handle, b, XA_LIMIT(1, PO_MAX_HANDLE - 1), GFP_KERNEL);
	if (ret)
		goto err_put;

	req.handle = handle;
	req.size = b->size;
	req.nseg = b->nseg;
	req.dma = b->segs[0].dma;
	req.mmap_offset = 0;
	if (b->kind == PCIEOWN_BUF_COHERENT || b->kind == PCIEOWN_BUF_CACHED)
		req.mmap_offset = (u64)(PO_BUF_BASE + handle) << PCIEOWN_MMAP_IDX_SHIFT;

	if (copy_to_user(arg, &req, sizeof(req))) {
		xa_erase(&pf->bufs, handle);
		ret = -EFAULT;
		goto err_put;
	}

	return 0;

err_put:
	po_buf_put(b);
	return ret;
}

static int po_buf_segs(struct po_file *pf, void __user *arg)
{
	struct pcieown_segs req;
	struct po_buf *b;
	int ret = 0;
	u32 n;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;

	b = po_buf_get(pf, req.handle);
	if (!b)
		return -ENOENT;

	n = 0;
	if (req.first < b->nseg)
		n = min(req.count, b->nseg - req.first);

	if (copy_to_user(u64_to_user_ptr(req.segs), b->segs + req.first, n * sizeof(*b->segs)))
		ret = -EFAULT;

	req.count = n;
	if (!ret && copy_to_user(arg, &req, sizeof(req)))
		ret = -EFAULT;

	po_buf_put(b);
	return ret;
}

/* the part of [off, off + len) in one mapped piece, synced */
static void po_sync_piece(struct device *dev, dma_addr_t dma, u64 start, u64 plen,
			  u64 off, u64 len, u32 dir)
{
	u64 from = max(off, start), to = min(off + len, start + plen);

	if (from >= to)
		return;

	if (dir == PCIEOWN_SYNC_TO_DEVICE)
		dma_sync_single_range_for_device(dev, dma, from - start, to - from, DMA_TO_DEVICE);
	else
		dma_sync_single_range_for_cpu(dev, dma, from - start, to - from, DMA_FROM_DEVICE);
}

static int po_buf_sync(struct po_file *pf, void __user *arg)
{
	struct device *dev = po_device(pf->po);
	struct pcieown_sync req;
	struct scatterlist *sg;
	struct po_buf *b;
	int ret = 0, i;
	u64 pos;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.dir != PCIEOWN_SYNC_TO_DEVICE && req.dir != PCIEOWN_SYNC_FROM_DEVICE)
		return -EINVAL;

	b = po_buf_get(pf, req.handle);
	if (!b)
		return -ENOENT;

	if (req.offset > b->size) {
		ret = -EINVAL;
		goto out;
	}
	if (!req.len || req.len > b->size - req.offset)
		req.len = b->size - req.offset;

	switch (b->kind) {
	case PCIEOWN_BUF_COHERENT:
		break;
	case PCIEOWN_BUF_DMABUF:
		if (req.dir == PCIEOWN_SYNC_TO_DEVICE)
			ret = dma_buf_end_cpu_access(b->dmabuf, DMA_TO_DEVICE);
		else
			ret = dma_buf_begin_cpu_access(b->dmabuf, DMA_FROM_DEVICE);
		break;
	default:
		if (b->page) {
			po_sync_piece(dev, b->dma, 0, b->size, req.offset, req.len, req.dir);
			break;
		}

		/* piece by mapped piece: a sync must not cross a mapping */
		pos = 0;
		for_each_sgtable_dma_sg(b->sgt, sg, i) {
			po_sync_piece(dev, sg_dma_address(sg), pos, sg_dma_len(sg),
				      req.offset, req.len, req.dir);
			pos += sg_dma_len(sg);
			if (pos >= req.offset + req.len)
				break;
		}
		break;
	}

out:
	po_buf_put(b);
	return ret;
}

static int po_buf_free(struct po_file *pf, void __user *arg)
{
	struct po_dev *po = pf->po;
	struct pcieown_free req;
	struct po_buf *b;
	bool master;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.flags & ~PCIEOWN_FREE_QUIESCE)
		return -EINVAL;

	b = xa_erase(&pf->bufs, req.handle);
	if (!b)
		return -ENOENT;

	if (req.flags & PCIEOWN_FREE_QUIESCE) {
		mutex_lock(&po->lock);
		master = po->master;
		po_quiesce_locked(po);
		po_buf_put(b);
		if (master)
			po_enable_locked(po);
		mutex_unlock(&po->lock);
	} else {
		po_buf_put(b);
	}

	return 0;
}

static int po_reset(struct po_file *pf)
{
	struct pci_dev *pdev = pf->po->pdev;
	int ret = -ENODEV;

	if (!capable(CAP_SYS_RAWIO))
		return -EPERM;

	device_lock(&pdev->dev);
	if (!READ_ONCE(pf->po->gone))
		ret = pci_reset_function_locked(pdev);
	device_unlock(&pdev->dev);

	return ret;
}

static long po_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct po_file *pf = file->private_data;
	struct po_dev *po = pf->po;
	void __user *uarg = (void __user *)arg;
	int ret;

	switch (cmd) {
	case PCIEOWN_INFO:
		return po_info(pf, uarg);
	case PCIEOWN_ENABLE:
		if (!capable(CAP_SYS_RAWIO))
			return -EPERM;
		mutex_lock(&po->lock);
		ret = po_enable_locked(po);
		mutex_unlock(&po->lock);
		return ret;
	case PCIEOWN_QUIESCE:
		mutex_lock(&po->lock);
		po_quiesce_locked(po);
		mutex_unlock(&po->lock);
		return 0;
	case PCIEOWN_RESET:
		return po_reset(pf);
	case PCIEOWN_IRQ_SET:
		return po_irq_set(pf, uarg);
	case PCIEOWN_BUF_NEW:
		return po_buf_new(pf, uarg);
	case PCIEOWN_BUF_SEGS:
		return po_buf_segs(pf, uarg);
	case PCIEOWN_BUF_SYNC:
		return po_buf_sync(pf, uarg);
	case PCIEOWN_BUF_FREE:
		return po_buf_free(pf, uarg);
	}

	return -ENOTTY;
}

/* ---- mmap --------------------------------------------------------------- */

static vm_fault_t po_bar_fault(struct vm_fault *vmf)
{
	struct vm_area_struct *vma = vmf->vma;
	struct po_dev *po = vma->vm_private_data;
	u64 off = (u64)vma->vm_pgoff << PAGE_SHIFT;
	int bar = off >> PCIEOWN_MMAP_IDX_SHIFT;
	vm_fault_t ret = VM_FAULT_SIGBUS;
	unsigned long addr, pfn;

	mutex_lock(&po->lock);
	if (po->gone || po->frozen)
		goto out;

	pfn = (pci_resource_start(po->pdev, bar) + (off & PO_OFF_MASK)) >> PAGE_SHIFT;
	for (addr = vma->vm_start; addr < vma->vm_end; addr += PAGE_SIZE, pfn++) {
		ret = vmf_insert_pfn(vma, addr, pfn);
		if (ret != VM_FAULT_NOPAGE)
			break;
	}
out:
	mutex_unlock(&po->lock);
	return ret;
}

static const struct vm_operations_struct po_bar_vm_ops = {
	.fault = po_bar_fault,
};

static int po_mmap_bar(struct po_file *pf, struct vm_area_struct *vma, int bar, u64 off)
{
	struct po_dev *po = pf->po;
	struct pci_dev *pdev = po->pdev;
	unsigned long flags = pci_resource_flags(pdev, bar);
	resource_size_t start = pci_resource_start(pdev, bar);
	u64 len = PAGE_ALIGN(pci_resource_len(pdev, bar));
	bool wc = off & PCIEOWN_MMAP_WC;
	int ret = 0;

	off &= PO_OFF_MASK;
	if (!(flags & IORESOURCE_MEM) || !len || offset_in_page(start))
		return -EINVAL;
	if (off >= len || vma->vm_end - vma->vm_start > len - off)
		return -EINVAL;
	if (wc && !(flags & IORESOURCE_PREFETCH) && !allow_wc_any)
		return -EPERM;

	mutex_lock(&po->lock);
	if (po->gone)
		ret = -ENODEV;
	else if (po->frozen)
		ret = -EIO;
	mutex_unlock(&po->lock);
	if (ret)
		return ret;

	vma->vm_page_prot = wc ? pgprot_writecombine(vma->vm_page_prot) :
				 pgprot_device(vma->vm_page_prot);
	vm_flags_set(vma, VM_IO | VM_PFNMAP | VM_DONTEXPAND | VM_DONTDUMP | VM_DONTCOPY);
	vma->vm_private_data = po;
	vma->vm_ops = &po_bar_vm_ops;
	return 0;
}

static void po_buf_vm_open(struct vm_area_struct *vma)
{
	struct po_buf *b = vma->vm_private_data;

	kref_get(&b->ref);
}

static void po_buf_vm_close(struct vm_area_struct *vma)
{
	po_buf_put(vma->vm_private_data);
}

static const struct vm_operations_struct po_buf_vm_ops = {
	.open = po_buf_vm_open,
	.close = po_buf_vm_close,
};

static int po_mmap_chunks(struct po_buf *b, struct vm_area_struct *vma)
{
	unsigned long addr = vma->vm_start, skip = vma->vm_pgoff << PAGE_SHIFT;
	struct scatterlist *sg;
	int ret, i;

	for_each_sgtable_sg(&b->table, sg, i) {
		unsigned long len = sg->length, pfn = page_to_pfn(sg_page(sg));

		if (skip >= len) {
			skip -= len;
			continue;
		}

		pfn += skip >> PAGE_SHIFT;
		len = min(len - skip, vma->vm_end - addr);
		skip = 0;

		ret = remap_pfn_range(vma, addr, pfn, len, vma->vm_page_prot);
		if (ret)
			return ret;

		addr += len;
		if (addr >= vma->vm_end)
			break;
	}

	return 0;
}

static int po_mmap_buf(struct po_file *pf, struct vm_area_struct *vma, u32 handle, u64 off)
{
	struct device *dev = po_device(pf->po);
	unsigned long pgoff = vma->vm_pgoff;
	struct po_buf *b;
	int ret;

	b = po_buf_get(pf, handle);
	if (!b)
		return -ENOENT;

	ret = -EINVAL;
	if (b->kind != PCIEOWN_BUF_COHERENT && b->kind != PCIEOWN_BUF_CACHED)
		goto err;
	if (off >= b->size || vma->vm_end - vma->vm_start > b->size - off)
		goto err;

	/* the dma_mmap_*() helpers take the offset into the buffer from vm_pgoff */
	vma->vm_pgoff = off >> PAGE_SHIFT;
	if (b->kind == PCIEOWN_BUF_COHERENT)
		ret = dma_mmap_coherent(dev, vma, b->vaddr, b->dma, b->size);
	else if (b->page)
		ret = dma_mmap_pages(dev, vma, b->size, b->page);
	else
		ret = po_mmap_chunks(b, vma);
	vma->vm_pgoff = pgoff;
	if (ret)
		goto err;

	vm_flags_set(vma, VM_DONTEXPAND | VM_DONTDUMP | VM_DONTCOPY);
	vma->vm_private_data = b;
	vma->vm_ops = &po_buf_vm_ops;
	return 0;

err:
	po_buf_put(b);
	return ret;
}

static int po_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct po_file *pf = file->private_data;
	u64 off = (u64)vma->vm_pgoff << PAGE_SHIFT;
	u64 idx = off >> PCIEOWN_MMAP_IDX_SHIFT;

	if (!(vma->vm_flags & VM_SHARED))
		return -EINVAL;

	if (idx < PCI_STD_NUM_BARS)
		return po_mmap_bar(pf, vma, idx, off & ((1ULL << PCIEOWN_MMAP_IDX_SHIFT) - 1));
	if (idx >= PO_BUF_BASE && idx < PO_BUF_BASE + PO_MAX_HANDLE)
		return po_mmap_buf(pf, vma, idx - PO_BUF_BASE,
				   off & ((1ULL << PCIEOWN_MMAP_IDX_SHIFT) - 1));

	return -EINVAL;
}

/* ---- events ------------------------------------------------------------- */

static bool po_pending(struct po_file *pf)
{
	struct po_dev *po = pf->po;
	int i;

	if (READ_ONCE(po->gone) != pf->seen_gone || READ_ONCE(po->generation) != pf->seen_gen)
		return true;

	for (i = 0; i < po->nvec; i++)
		if (atomic64_read(&po->vec[i].count) != pf->seen[i])
			return true;

	return false;
}

static int po_collect(struct po_file *pf, struct pcieown_event *ev, int room)
{
	struct po_dev *po = pf->po;
	int n = 0, i;
	u32 gen;

	mutex_lock(&pf->lock);

	if (READ_ONCE(po->gone) && !pf->seen_gone && n < room) {
		ev[n++] = (struct pcieown_event){ .type = PCIEOWN_EV_GONE };
		pf->seen_gone = true;
	}

	gen = READ_ONCE(po->generation);
	if (gen != pf->seen_gen && n < room) {
		ev[n].type = READ_ONCE(po->frozen) ? PCIEOWN_EV_DOWN : PCIEOWN_EV_UP;
		ev[n].index = gen;
		ev[n].count = 0;
		n++;
		pf->seen_gen = gen;
	}

	for (i = 0; i < po->nvec && n < room; i++) {
		u64 count = atomic64_read(&po->vec[i].count);

		if (count == pf->seen[i])
			continue;

		ev[n].type = PCIEOWN_EV_IRQ;
		ev[n].index = i;
		ev[n].count = count;
		n++;
		pf->seen[i] = count;
	}

	mutex_unlock(&pf->lock);
	return n;
}

static ssize_t po_read(struct file *file, char __user *buf, size_t len, loff_t *ppos)
{
	struct po_file *pf = file->private_data;
	struct po_dev *po = pf->po;
	struct pcieown_event ev[8];
	int n, ret;

	if (len < sizeof(ev[0]))
		return -EINVAL;

	for (;;) {
		n = po_collect(pf, ev, min_t(size_t, len / sizeof(ev[0]), ARRAY_SIZE(ev)));
		if (n)
			break;
		if (READ_ONCE(po->gone))
			return 0;
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;

		ret = wait_event_interruptible(po->wq, po_pending(pf));
		if (ret)
			return ret;
	}

	if (copy_to_user(buf, ev, n * sizeof(ev[0])))
		return -EFAULT;

	return n * sizeof(ev[0]);
}

static __poll_t po_poll(struct file *file, poll_table *wait)
{
	struct po_file *pf = file->private_data;
	struct po_dev *po = pf->po;
	__poll_t mask = 0;
	int i;

	poll_wait(file, &po->wq, wait);

	for (i = 0; i < po->nvec; i++)
		if (atomic64_read(&po->vec[i].count) != pf->seen[i])
			mask |= EPOLLIN | EPOLLRDNORM;

	if (READ_ONCE(po->generation) != pf->seen_gen)
		mask |= EPOLLPRI;

	if (READ_ONCE(po->gone))
		mask |= EPOLLHUP | EPOLLERR | (pf->seen_gone ? 0 : EPOLLPRI);

	return mask;
}

/* ---- open and close ----------------------------------------------------- */

static int po_open(struct inode *inode, struct file *file)
{
	struct po_dev *po = container_of(file->private_data, struct po_dev, misc);
	struct po_file *pf;
	int i;

	pf = kzalloc_obj(struct po_file);
	if (!pf)
		return -ENOMEM;

	mutex_init(&pf->lock);
	xa_init_flags(&pf->bufs, XA_FLAGS_ALLOC1);
	pf->po = po;
	pf->file = file;

	/* misc_open() holds misc_mtx: remove can't get past misc_deregister() now */
	mutex_lock(&po->lock);
	if (po->gone) {
		mutex_unlock(&po->lock);
		kfree(pf);
		return -ENODEV;
	}

	kref_get(&po->ref);
	pf->seen_gen = po->generation;
	for (i = 0; i < po->nvec; i++)
		pf->seen[i] = atomic64_read(&po->vec[i].count);
	list_add(&pf->node, &po->files);
	mutex_unlock(&po->lock);

	file->private_data = pf;
	return nonseekable_open(inode, file);
}

/*
 * The card may still be writing into this file's buffers, so they wait in the
 * graveyard for the next quiesce.  The last file to close quiesces the card.
 */
static int po_release(struct inode *inode, struct file *file)
{
	struct po_file *pf = file->private_data;
	struct po_dev *po = pf->po;
	struct eventfd_ctx *old[PO_MAX_VEC] = { };
	struct po_buf *b;
	unsigned long id;
	int i;

	mutex_lock(&po->lock);

	for (i = 0; i < po->nvec; i++) {
		struct po_vec *v = &po->vec[i];

		if (v->owner != pf)
			continue;
		old[i] = rcu_replace_pointer(v->trigger, NULL, lockdep_is_held(&po->lock));
		v->owner = NULL;
	}

	list_del(&pf->node);

	xa_for_each(&pf->bufs, id, b)
		list_add_tail(&b->node, &po->graveyard);
	xa_destroy(&pf->bufs);

	if (list_empty(&po->files) || po->gone)
		po_quiesce_locked(po);

	mutex_unlock(&po->lock);

	synchronize_rcu();
	for (i = 0; i < PO_MAX_VEC; i++)
		if (old[i])
			eventfd_ctx_put(old[i]);

	kfree(pf);
	kref_put(&po->ref, po_release_dev);
	return 0;
}

static const struct file_operations po_fops = {
	.owner = THIS_MODULE,
	.open = po_open,
	.release = po_release,
	.read = po_read,
	.poll = po_poll,
	.mmap = po_mmap,
	.unlocked_ioctl = po_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

/* ---- the PCI driver ----------------------------------------------------- */

static pci_ers_result_t po_error_detected(struct pci_dev *pdev, pci_channel_state_t state)
{
	struct po_dev *po = pci_get_drvdata(pdev);

	po_down(po);

	mutex_lock(&po->lock);
	po_quiesce_locked(po);
	/* lost for good: as if removed, until a remove and a rescan */
	if (state == pci_channel_io_perm_failure)
		po->gone = true;
	mutex_unlock(&po->lock);

	if (state == pci_channel_io_perm_failure) {
		wake_up_interruptible_all(&po->wq);
		return PCI_ERS_RESULT_DISCONNECT;
	}

	return PCI_ERS_RESULT_NEED_RESET;
}

static pci_ers_result_t po_slot_reset(struct pci_dev *pdev)
{
	struct po_dev *po = pci_get_drvdata(pdev);
	u16 cmd;

	/*
	 * With RRS visibility on, the wait after the reset takes an absent
	 * card (~0) for a ready one, and a reloaded FPGA may still be loading
	 * or be another design: then the card is lost, not recovered.
	 */
	if (!pci_device_is_present(pdev) || pci_get_dsn(pdev) != po->dsn)
		return PCI_ERS_RESULT_DISCONNECT;

	pci_restore_state(pdev);
	pci_clear_master(pdev);
	pci_read_config_word(pdev, PCI_COMMAND, &cmd);
	if (!(cmd & PCI_COMMAND_MEMORY))
		return PCI_ERS_RESULT_DISCONNECT;
	pci_save_state(pdev);

	return PCI_ERS_RESULT_RECOVERED;
}

static void po_resume(struct pci_dev *pdev)
{
	po_up(pci_get_drvdata(pdev));
}

static void po_reset_prepare(struct pci_dev *pdev)
{
	struct po_dev *po = pci_get_drvdata(pdev);

	mutex_lock(&po->lock);
	po_quiesce_locked(po);
	mutex_unlock(&po->lock);

	po_down(po);
}

static void po_reset_done(struct pci_dev *pdev)
{
	po_up(pci_get_drvdata(pdev));
}

static const struct pci_error_handlers po_err_handlers = {
	.error_detected = po_error_detected,
	.slot_reset = po_slot_reset,
	.resume = po_resume,
	.reset_prepare = po_reset_prepare,
	.reset_done = po_reset_done,
};

static int po_probe(struct pci_dev *pdev, const struct pci_device_id *id)
{
	struct device *dev = &pdev->dev;
	struct po_dev *po;
	int ret, i;

	po = kzalloc_obj(struct po_dev);
	if (!po)
		return -ENOMEM;

	kref_init(&po->ref);
	mutex_init(&po->lock);
	init_waitqueue_head(&po->wq);
	INIT_LIST_HEAD(&po->files);
	INIT_LIST_HEAD(&po->graveyard);
	po->pdev = pci_dev_get(pdev);

	po->id = ida_alloc(&po_ida, GFP_KERNEL);
	if (po->id < 0) {
		ret = po->id;
		pci_dev_put(pdev);
		kfree(po);
		return ret;
	}

	po->misc.name = kasprintf(GFP_KERNEL, "pcieown%d", po->id);
	po->misc.nodename = kasprintf(GFP_KERNEL, "pcieown/%s", pci_name(pdev));
	if (!po->misc.name || !po->misc.nodename) {
		ret = -ENOMEM;
		goto err_put;
	}

	ret = pci_enable_device_mem(pdev);
	if (ret)
		goto err_put;

	ret = pci_request_mem_regions(pdev, "pcieown");
	if (ret)
		goto err_disable;

	po->dma_bits = clamp(dma_bits, 32U, 64U);
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(po->dma_bits));
	if (ret) {
		po->dma_bits = 32;
		ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
		if (ret)
			goto err_regions;
	}

	/* off until a user asks for it */
	pci_clear_master(pdev);

	/* MSI only: an INTx line is level and would need an ack on the card */
	ret = pci_alloc_irq_vectors(pdev, 1, PO_MAX_VEC, PCI_IRQ_MSIX | PCI_IRQ_MSI);
	if (ret < 0) {
		dev_warn(dev, "no MSI (%d), interrupts unavailable\n", ret);
		ret = 0;
	}
	po->nvec = ret;

	for (i = 0; i < po->nvec; i++) {
		struct po_vec *v = &po->vec[i];

		v->po = po;
		v->irq = pci_irq_vector(pdev, i);
		snprintf(v->name, sizeof(v->name), "pcieown%d-%d", po->id, i);

		ret = request_irq(v->irq, po_irq, 0, v->name, v);
		if (ret)
			goto err_irqs;
	}

	po->dsn = pci_get_dsn(pdev);
	pci_save_state(pdev);
	pci_set_drvdata(pdev, po);

	po->misc.minor = MISC_DYNAMIC_MINOR;
	po->misc.fops = &po_fops;
	po->misc.parent = dev;
	po->misc.mode = 0600;
	ret = misc_register(&po->misc);
	if (ret)
		goto err_irqs;

	dev_info(dev, "/dev/%s: %d %s vector(s), %u-bit DMA\n", po->misc.nodename, po->nvec,
		 pdev->msix_enabled ? "MSI-X" : "MSI", po->dma_bits);
	return 0;

err_irqs:
	while (i--)
		free_irq(po->vec[i].irq, &po->vec[i]);
	pci_free_irq_vectors(pdev);
err_regions:
	pci_release_mem_regions(pdev);
err_disable:
	pci_disable_device(pdev);
err_put:
	kref_put(&po->ref, po_release_dev);
	return ret;
}

static void po_remove(struct pci_dev *pdev)
{
	struct po_dev *po = pci_get_drvdata(pdev);
	int i;

	misc_deregister(&po->misc);

	mutex_lock(&po->lock);
	po_quiesce_locked(po);
	po->gone = true;
	mutex_unlock(&po->lock);

	po_revoke(po);
	wake_up_interruptible_all(&po->wq);

	for (i = 0; i < po->nvec; i++)
		free_irq(po->vec[i].irq, &po->vec[i]);
	pci_free_irq_vectors(pdev);

	pci_release_mem_regions(pdev);
	pci_disable_device(pdev);
	kref_put(&po->ref, po_release_dev);
}

static const struct pci_device_id po_ids[] = {
	{ PCI_DEVICE(PCI_VENDOR_ID_XILINX, 0x7f01) },	/* softmcu rtl/pcie */
	{ }
};
MODULE_DEVICE_TABLE(pci, po_ids);

static struct pci_driver po_driver = {
	.name = "pcieown",
	.id_table = po_ids,
	.probe = po_probe,
	.remove = po_remove,
	.err_handler = &po_err_handlers,
};
module_pci_driver(po_driver);

MODULE_AUTHOR("Ondrej Jirman <megi@xff.cz>");
MODULE_DESCRIPTION("Userspace access to FPGA PCIe endpoints");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("DMA_BUF");
