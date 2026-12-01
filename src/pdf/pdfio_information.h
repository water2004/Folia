#pragma once

#include "pdfio.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    const char* key;
    const unsigned char* utf16be;
    size_t size;
} folia_pdf_info_entry;

bool folia_pdf_write_info(pdfio_file_t* file, const folia_pdf_info_entry* entries, size_t count);

#ifdef __cplusplus
}
#endif
