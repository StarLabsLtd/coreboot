/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef VENDORCODE_AMD_OPENSIL_PHOENIX_POC_CONTEXT_H
#define VENDORCODE_AMD_OPENSIL_PHOENIX_POC_CONTEXT_H

#include <xSIM-api.h>

/* Return the openSIL context. Dies if the openSIL CBMEM area is missing. */
SIL_CONTEXT opensil_context(void);

#endif
