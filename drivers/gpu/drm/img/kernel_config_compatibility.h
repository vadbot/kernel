/*************************************************************************/ /*!
@Title          Kernel config compatibility define options
@Copyright      Copyright (c) Imagination Technologies Ltd. All Rights Reserved
@Description    This file is exclusively for Linux config kernel options.
@License        Dual MIT/GPLv2

The contents of this file are subject to the MIT license as set out below.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

Alternatively, the contents of this file may be used under the terms of
the GNU General Public License Version 2 ("GPL") in which case the provisions
of GPL are applicable instead of those above.

If you wish to allow use of your version of this file only under the terms of
GPL, and not to allow others to use your version of this file under the terms
of the MIT license, indicate your decision by deleting the provisions above
and replace them with the notice and other provisions required by GPL as set
out in the file called "GPL-COPYING" included in this distribution. If you do
not delete the provisions above, a recipient may use your version of this file
under the terms of either the MIT license or GPL.

This License is also included in this distribution in the file called
"MIT-COPYING".

EXCEPT AS OTHERWISE STATED IN A NEGOTIATED AGREEMENT: (A) THE SOFTWARE IS
PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING
BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
PURPOSE AND NONINFRINGEMENT; AND (B) IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/ /**************************************************************************/

#ifndef __KERNEL_CONFIG_COMPATIBILITY_H__
#define __KERNEL_CONFIG_COMPATIBILITY_H__

#include <linux/version.h>

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0))
/*
 * strlcpy() was removed from the kernel (replaced by strscpy(), which shares
 * the same 3-argument calling convention). Map it so the vendor driver builds
 * on 6.x+ kernels.
 */
#ifndef strlcpy
#define strlcpy strscpy
#endif
#endif

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0))
/*
 * The pfn_t type and <linux/pfn_t.h> (devmap/XIP page mechanism) were removed
 * from the kernel in 6.x. The PineTab-V GPU uses normal system memory (no
 * devmap/XIP frames), so map pfn_t to a plain pfn (unsigned long). The helper
 * macros expand at their use sites, where pfn_to_page()/pfn_valid()/
 * page_to_pfn()/PAGE_SHIFT are already provided by the driver's own includes.
 */
#ifndef _IMG_PFN_T_COMPAT_
#define _IMG_PFN_T_COMPAT_
typedef unsigned long pfn_t;
#define pfn_t_to_pfn(p)		(p)
#define pfn_t_to_page(p)		pfn_to_page(p)
#define pfn_t_valid(p)		pfn_valid(p)
#define pfn_t_has_page(p)		pfn_valid(p)
#define phys_to_pfn_t(a, f)		((unsigned long)((a) >> PAGE_SHIFT))
#define page_to_pfn_t(p)		page_to_pfn(p)
#endif
#endif

#if (LINUX_VERSION_CODE < KERNEL_VERSION(4, 3, 0))
#ifdef SUPPORT_DRM_FBDEV_EMULATION
#define CONFIG_DRM_FBDEV_EMULATION
#endif
#endif

#endif /* __KERNEL_CONFIG_COMPATIBILITY_H__ */
