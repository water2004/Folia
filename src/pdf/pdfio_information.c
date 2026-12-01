#include "pdfio-private.h"
#include "pdfio_information.h"

// PDFio's public setters use the same string for XMP and the Info dictionary.
// PDF 1.7 requires a different encoding for non-ASCII Info strings.
bool folia_pdf_write_info(pdfio_file_t* file, const folia_pdf_info_entry* entries, size_t count)
{
    if (!file || !file->info_obj) return false;
    pdfio_dict_t* info = pdfioObjGetDict(file->info_obj);
    if (!info) return false;
    for (size_t i = 0; i < count; ++i)
    {
        const folia_pdf_info_entry* entry = entries + i;
        if (!pdfioDictSetBinary(info, entry->key, entry->utf16be, entry->size)) return false;
    }
    return pdfioObjClose(file->info_obj);
}
