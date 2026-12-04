#pragma once

#include <algorithm>
#include "stored_picture.h"

class CandidatePageWriter {
   StoredPictureHeader header;
   const uint32_t logicalLimit;
   uint32_t mismatchingPages = 0;
   uint32_t lastMismatch = UINT32_MAX;
   uint32_t encodedLength = 0;
   uint32_t nextSpare = 0;
   uint32_t relocatedPages = 0;
   alignas(4) uint8_t page[storedPicturePageSize];

   template<class File>
   bool storeEncodedPage(File &file, uint32_t offset, uint32_t count) {
      alignas(4) uint8_t inverted[storedPicturePageSize];
      for (uint32_t i = 0; i < count; ++i) inverted[i] = uint8_t(~page[i]);
      const uint32_t base = file.getFlashAddress();
      if (writeAndVerifyRangeRaw(base + storedPictureHeaderSize + offset, inverted, count)) return true;

      // Spare pages grow down from the end of this inactive slot. A failed
      // physical page is never reprogrammed with the opposite polarity.
      const uint32_t dataEnd = storedPictureHeaderSize + logicalLimit;
      bool useInversion = false;
      while (nextSpare < StoredPictureHeader::spareEntries && nextSpare < file.size() / storedPicturePageSize) {
         const uint32_t ordinal = nextSpare++;
         const uint32_t position = StoredPictureHeader::sparePosition(file.size(), ordinal);
         if (position < dataEnd || !waitFlashIdle()) return false;
         if (writeAndVerifyRangeRaw(base + position, useInversion ? inverted : page, count)) {
            if (!header.setSparePage(ordinal, offset / storedPicturePageSize, useInversion)) return false;
            ++relocatedPages;
            return true;
         }
         useInversion = !useInversion;
      }
      return false;
   }

public:
   explicit CandidatePageWriter(uint32_t limit) : logicalLimit(limit) {
      header.initializeSpareFormat(limit);
   }
   uint32_t faultPages() const { return mismatchingPages; }
   uint32_t sparePagesUsed() const { return relocatedPages; }

   template<class File>
   bool write(File &file, const uint8_t *input, uint32_t count, bool retry) {
      const uint32_t prefix = retry ? storedPictureHeaderSize : 0;
      const uint32_t start = retry ? encodedLength : file.position();
      if (logicalLimit > StoredPictureHeader::maxLength || file.size() < prefix ||
          logicalLimit > file.size() - prefix || start > logicalLimit || count > logicalLimit - start)
         return false;

      uint32_t offset = start;
      while (count) {
         const uint32_t within = offset % storedPicturePageSize;
         const uint32_t part = std::min(count, storedPicturePageSize - within);
         if (retry) {
            memcpy(page + within, input, part);
            if (within + part == storedPicturePageSize &&
                !storeEncodedPage(file, offset - within, storedPicturePageSize)) return false;
         } else {
            const uint32_t address = file.getFlashAddress() + offset;
            if (!waitFlashIdle()) return false;
            SerialFlash.write(address, input, part);
            if (!waitFlashIdle()) return false;
            memset(page, 0xff, sizeof(page));
            SerialFlash.read(address, page, part);
            const uint32_t index = offset / storedPicturePageSize;
            if (index != lastMismatch && memcmp(page, input, part)) {
               lastMismatch = index;
               ++mismatchingPages;
            }
         }
         offset += part;
         input += part;
         count -= part;
      }
      if (retry) encodedLength = offset;
      file.seek(prefix + offset);
      return true;
   }

   template<class File>
   bool writeHeader(File &file, uint32_t length) {
      if (!length || length != encodedLength || length > logicalLimit) return false;
      const uint32_t pending = length % storedPicturePageSize;
      if (pending && !storeEncodedPage(file, length - pending, pending)) return false;
      header.setLength(length);
      header.seal();
      return writeAndVerifyRangeRaw(file.getFlashAddress(), header.bytes, sizeof(header.bytes));
   }
};
