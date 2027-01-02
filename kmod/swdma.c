// SPDX-License-Identifier: GPL-2.0
/* One DMA buffer that the BCM4356 may write to, visible to user space as /dev/swdma (root only).
 * read: "<bus address hex> <size>\n"; mmap: the buffer. Does not touch the chip or brcmfmac.
 * mmap from SIZE on: the same pages once more, read only and cached. The chip writes past the processor's caches, so who reads there has to
 * throw away what the cache has of a place first (dc civac, allowed in user space), after the data is known to have arrived. Worth it: the
 * plain mapping is uncached, and copying HDZero's 106 MB/s out of it took up to 64 % of a core. */
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/miscdevice.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <linux/uaccess.h>

#define SIZE (4u << 20)
static struct pci_dev *pdev;
static void *cpu;
static dma_addr_t bus;

static ssize_t swdma_read(struct file *f, char __user *u, size_t n, loff_t *off)
{
	char b[48];
	int l = scnprintf(b, sizeof(b), "%llx %u\n", (unsigned long long)bus, SIZE);
	return simple_read_from_buffer(u, n, off, b, l);
}
static int cached_mmap(struct vm_area_struct *v)
{
	unsigned long o, n = v->vm_end - v->vm_start;
	int e = 0;

	if (n > SIZE || !(v->vm_flags & VM_SHARED))
		return -EINVAL;
	if (v->vm_flags & VM_WRITE)
		return -EPERM;	/* a dirty line written back later would destroy samples */
	v->vm_flags &= ~VM_MAYWRITE;
	for (o = 0; o < n && !e; o += PAGE_SIZE) {
		void *a = (char *)cpu + o;
		struct page *p = is_vmalloc_addr(a) ? vmalloc_to_page(a) : virt_to_page(a);

		e = p ? remap_pfn_range(v, v->vm_start + o, page_to_pfn(p), PAGE_SIZE, v->vm_page_prot) : -ENXIO;
	}
	return e;
}
static int swdma_mmap(struct file *f, struct vm_area_struct *v)
{
	if (v->vm_pgoff == SIZE >> PAGE_SHIFT)
		return cached_mmap(v);
	if (v->vm_pgoff || v->vm_end - v->vm_start > SIZE)
		return -EINVAL;
	return dma_mmap_coherent(&pdev->dev, v, cpu, bus, v->vm_end - v->vm_start);
}
static const struct file_operations fops = { .owner = THIS_MODULE, .read = swdma_read, .mmap = swdma_mmap, .llseek = default_llseek };
static struct miscdevice misc = { .minor = MISC_DYNAMIC_MINOR, .name = "swdma", .fops = &fops, .mode = 0600 };

static int __init swdma_init(void)
{
	int e;
	pdev = pci_get_device(0x14e4, 0x43ec, NULL);
	if (!pdev)
		return -ENODEV;
	cpu = dma_zalloc_coherent(&pdev->dev, SIZE, &bus, GFP_KERNEL);
	e = cpu ? 0 : -ENOMEM;
	if (!e && ((bus + SIZE) >> 32 || bus & 0xfff))
		e = -ERANGE;	/* the firmware gets 32 address bits */
	if (!e)
		e = misc_register(&misc);
	if (e) {
		if (cpu)
			dma_free_coherent(&pdev->dev, SIZE, cpu, bus);
		pci_dev_put(pdev);
		return e;
	}
	dev_info(&pdev->dev, "swdma: %u bytes at bus %pad\n", SIZE, &bus);
	return 0;
}
static void __exit swdma_exit(void)
{
	misc_deregister(&misc);
	dma_free_coherent(&pdev->dev, SIZE, cpu, bus);
	pci_dev_put(pdev);
}
module_init(swdma_init);
module_exit(swdma_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("DMA buffer for BCM4356 IQ streaming");
