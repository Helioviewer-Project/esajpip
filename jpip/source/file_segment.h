#pragma once

#include <cstdint>

namespace jpip {

    /**
     * Identifies a data segment of a file. This segment is defined by an offset
     * and a length (number of bytes), both of them with an unsigned integer of
     * 64 bits.
     */
    class FileSegment {
    public:
        uint64_t offset;    ///< Offset of the data segment.
        uint64_t length;    ///< Length of the data segment.

        /**
         * Identifies a null segment, with the offset as well as the length
         * set to zero.
         */
        static const FileSegment Null;

        /**
         * Initializes all the member variables with zero, being a
         * null segment.
         */
        FileSegment() {
            offset = length = 0;
        }

        /**
         * Initializes the segment with the given parameters.
         * @param offset Offset of the segment.
         * @param length Length of the segment.
         */
        FileSegment(uint64_t offset, uint64_t length) {
            this->offset = offset;
            this->length = length;
        }

        /**
         * Returns <code>true</code> if the segment is contiguous to
         * another given segment, so the first byte of the given segment
         * is just the next byte after the last byte of the segment.
         */
        bool IsContiguousTo(const FileSegment &segment) const {
            return offset + length == segment.offset;
        }

        bool operator==(const FileSegment &segment) const {
            return offset == segment.offset && length == segment.length;
        }

        bool operator!=(const FileSegment &segment) const {
            return offset != segment.offset || length != segment.length;
        }
    };
}
