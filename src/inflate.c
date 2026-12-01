#include "inflate.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

// A compact DEFLATE decoder (RFC 1951) wrapped in the gzip container
// (RFC 1952).  Canonical Huffman codes are decoded bit by bit: slower than a
// lookup-table inflate, and entirely fast enough for package archives.

#define window_size 32768u
#define max_code_bits 15u

struct bit_reader {
    FILE*         file;
    unsigned char buffer[8192];
    size_t        position;
    size_t        available;
    unsigned      accumulator;
    unsigned      count;
};

struct huffman {
    unsigned short counts[max_code_bits + 1];
    unsigned short symbols[288];
};

struct output {
    const struct pkg_gunzip_sink* sink;
    unsigned char                 window[window_size];
    unsigned char                 buffer[65536];
    size_t                        position;
    size_t                        buffered;
    size_t                        total;
    size_t                        limit;
    uint32_t                      crc;
};

static int fail(char* error, size_t size, const char* text) {
    if (error != NULL && size != 0)
        snprintf(error, size, "%s", text);

    return -1;
}

/* ---- CRC32 ----------------------------------------------------------- */

static uint32_t crc_table[256];
static int      crc_ready;

static void crc_init(void) {
    for (uint32_t index = 0; index < 256; ++index) {
        uint32_t value = index;

        for (unsigned bit = 0; bit < 8; ++bit) {
            value = (value & 1u) != 0 ? 0xedb88320u ^ (value >> 1) : value >> 1;
        }

        crc_table[index] = value;
    }

    crc_ready = 1;
}

static uint32_t crc_update(uint32_t crc, const unsigned char* data, size_t length) {
    if (!crc_ready)
        crc_init();

    crc = ~crc;

    for (size_t index = 0; index < length; ++index) {
        crc = crc_table[(crc ^ data[index]) & 0xffu] ^ (crc >> 8);
    }

    return ~crc;
}

/* ---- Bit input ------------------------------------------------------- */

static int bits_fill(struct bit_reader* reader) {
    if (reader->position == reader->available) {
        reader->available = fread(reader->buffer, 1, sizeof reader->buffer, reader->file);
        reader->position  = 0;

        if (reader->available == 0)
            return 0;
    }

    reader->accumulator |= (unsigned) reader->buffer[reader->position++] << reader->count;
    reader->count += 8;

    return 1;
}

static int bits_read(struct bit_reader* reader, unsigned need, unsigned* value) {
    while (reader->count < need) {
        if (!bits_fill(reader))
            return 0;
    }

    *value = reader->accumulator & ((1u << need) - 1u);

    reader->accumulator >>= need;
    reader->count -= need;

    return 1;
}

static unsigned bits_drop_to_byte(struct bit_reader* reader) {
    const unsigned dropped = reader->count % 8u;

    reader->accumulator >>= dropped;
    reader->count -= dropped;

    return dropped;
}

/* ---- Canonical Huffman ----------------------------------------------- */

static int huffman_build(struct huffman* table, const unsigned char* lengths,
                         unsigned count, char* error, size_t error_size,
                         const char* label) {
    memset(table->counts, 0, sizeof table->counts);

    for (unsigned symbol = 0; symbol < count; ++symbol) {
        ++table->counts[lengths[symbol]];
    }

    table->counts[0] = 0;

    int left = 1;

    for (unsigned length = 1; length <= max_code_bits; ++length) {
        left <<= 1;
        left -= (int) table->counts[length];

        if (left < 0) {
            (void) label;

            return fail(error, error_size, "over-subscribed Huffman code");
        }
    }

    unsigned short offsets[max_code_bits + 1];

    offsets[1] = 0;

    for (unsigned length = 1; length < max_code_bits; ++length) {
        offsets[length + 1] = (unsigned short) (offsets[length] + table->counts[length]);
    }

    for (unsigned symbol = 0; symbol < count; ++symbol) {
        if (lengths[symbol] != 0)
            table->symbols[offsets[lengths[symbol]]++] = (unsigned short) symbol;
    }

    return 0;
}

static int huffman_decode(struct bit_reader* reader, const struct huffman* table,
                          unsigned* symbol, char* error, size_t error_size) {
    int code  = 0;
    int first = 0;
    int index = 0;

    for (unsigned length = 1; length <= max_code_bits; ++length) {
        unsigned bit;

        if (!bits_read(reader, 1, &bit))
            return fail(error, error_size, "truncated Huffman code");

        code |= (int) bit;

        const int count = (int) table->counts[length];

        if (code - first < count) {
            *symbol = table->symbols[index + (code - first)];

            return 0;
        }

        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }

    return fail(error, error_size, "invalid Huffman code");
}

/* ---- Output ---------------------------------------------------------- */

static int output_flush(struct output* out, char* error, size_t error_size) {
    if (out->buffered == 0)
        return 0;

    out->crc = crc_update(out->crc, out->buffer, out->buffered);

    if (out->sink->write(out->sink->context, out->buffer, out->buffered) != 0) {
        // The sink owns the message: keep it instead of masking it with a
        // generic one.
        if (error != NULL && error_size != 0 && error[0] == '\0')
            snprintf(error, error_size, "failed to consume decompressed data");

        return -1;
    }

    out->buffered = 0;

    return 0;
}

static int output_byte(struct output* out, unsigned char value, char* error,
                       size_t error_size) {
    if (out->total >= out->limit)
        return fail(error, error_size, "decompressed size exceeds the limit");

    out->window[out->position] = value;
    out->position              = (out->position + 1u) & (window_size - 1u);

    out->buffer[out->buffered++] = value;

    ++out->total;

    if (out->buffered == sizeof out->buffer)
        return output_flush(out, error, error_size);

    return 0;
}

/* ---- Block decoding -------------------------------------------------- */

static int inflate_block(struct bit_reader* reader, struct output* out, char* error,
                         size_t error_size) {
    unsigned final;
    unsigned type;

    if (!bits_read(reader, 1, &final) || !bits_read(reader, 2, &type))
        return fail(error, error_size, "truncated block header");

    if (type == 0) {
        unsigned stored[2];

        bits_drop_to_byte(reader);

        for (unsigned index = 0; index < 2; ++index) {
            if (!bits_read(reader, 16, &stored[index]))
                return fail(error, error_size, "truncated stored length");
        }

        const unsigned length  = stored[0] & 0xffffu;
        const unsigned inverse = stored[1] & 0xffffu;

        if ((length ^ 0xffffu) != inverse)
            return fail(error, error_size, "stored block length mismatch");

        for (unsigned index = 0; index < length; ++index) {
            unsigned byte;

            if (!bits_read(reader, 8, &byte))
                return fail(error, error_size, "truncated stored block");

            if (output_byte(out, (unsigned char) byte, error, error_size) != 0)
                return -1;
        }

        return (int) final;
    }

    if (type == 3)
        return fail(error, error_size, "reserved block type");

    struct huffman literals;
    struct huffman distances;

    if (type == 1) {
        unsigned char literal_lengths[288];
        unsigned char distance_lengths[30];

        for (unsigned symbol = 0; symbol < 144; ++symbol) {
            literal_lengths[symbol] = 8;
        }

        for (unsigned symbol = 144; symbol < 256; ++symbol) {
            literal_lengths[symbol] = 9;
        }

        for (unsigned symbol = 256; symbol < 280; ++symbol) {
            literal_lengths[symbol] = 7;
        }

        for (unsigned symbol = 280; symbol < 288; ++symbol) {
            literal_lengths[symbol] = 8;
        }

        for (unsigned symbol = 0; symbol < 30; ++symbol) {
            distance_lengths[symbol] = 5;
        }

        if (huffman_build(&literals, literal_lengths, 288, error, error_size,
                          "fixed-literal") != 0 ||
            huffman_build(&distances, distance_lengths, 30, error, error_size,
                          "fixed-distance") != 0)
            return -1;
    }
    else {
        unsigned header[3];

        // RFC 1951 3.2.7: HLIT and HDIST are five bits, HCLEN is four.
        if (!bits_read(reader, 5, &header[0]) || !bits_read(reader, 5, &header[1]) ||
            !bits_read(reader, 4, &header[2]))
            return fail(error, error_size, "truncated dynamic header");

        const unsigned literal_count  = header[0] + 257u;
        const unsigned distance_count = header[1] + 1u;
        const unsigned code_count     = header[2] + 4u;

        static const unsigned char order[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                                11, 4,  12, 3, 13, 2, 14, 1, 15};

        unsigned char code_lengths[19] = {0};

        for (unsigned index = 0; index < code_count; ++index) {
            unsigned value;

            if (!bits_read(reader, 3, &value))
                return fail(error, error_size, "truncated code lengths");

            code_lengths[order[index]] = (unsigned char) value;
        }

        struct huffman code_table;

        if (huffman_build(&code_table, code_lengths, 19, error, error_size,
                          "code-length") != 0)
            return -1;

        unsigned char lengths[288 + 32] = {0};
        unsigned      total             = literal_count + distance_count;
        unsigned      index             = 0;

        while (index < total) {
            unsigned symbol;

            if (huffman_decode(reader, &code_table, &symbol, error, error_size) != 0)
                return -1;

            if (symbol < 16) {
                lengths[index++] = (unsigned char) symbol;

                continue;
            }

            unsigned repeat;
            unsigned value = 0;

            if (symbol == 16) {
                if (index == 0)
                    return fail(error, error_size, "repeat with no previous length");

                value = lengths[index - 1];

                if (!bits_read(reader, 2, &repeat))
                    return fail(error, error_size, "truncated repeat length");

                repeat += 3;
            }
            else if (symbol == 17) {
                if (!bits_read(reader, 3, &repeat))
                    return fail(error, error_size, "truncated repeat length");

                repeat += 3;
            }
            else if (symbol == 18) {
                if (!bits_read(reader, 7, &repeat))
                    return fail(error, error_size, "truncated repeat length");

                repeat += 11;
            }
            else {
                return fail(error, error_size, "invalid code length symbol");
            }

            if (index + repeat > total)
                return fail(error, error_size, "code length repeat overflow");

            while (repeat-- != 0) {
                lengths[index++] = (unsigned char) value;
            }
        }

        if (lengths[256] == 0)
            return fail(error, error_size, "missing end-of-block code");

        if (huffman_build(&literals, lengths, literal_count, error, error_size,
                          "literal") != 0 ||
            huffman_build(&distances, lengths + literal_count, distance_count, error,
                          error_size, "distance") != 0)
            return -1;
    }

    static const unsigned short length_base[29] = {
        3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const unsigned char  length_extra[29]  = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
                                                     1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
                                                     4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const unsigned short distance_base[30] = {
        1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
        33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const unsigned char distance_extra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

    for (;;) {
        unsigned symbol;

        if (huffman_decode(reader, &literals, &symbol, error, error_size) != 0)
            return -1;

        if (symbol < 256) {
            if (output_byte(out, (unsigned char) symbol, error, error_size) != 0)
                return -1;

            continue;
        }

        if (symbol == 256)
            return (int) final;

        symbol -= 257;
        if (symbol >= 29)
            return fail(error, error_size, "invalid length symbol");

        unsigned extra = 0;

        if (length_extra[symbol] != 0 && !bits_read(reader, length_extra[symbol], &extra))
            return fail(error, error_size, "truncated length");

        const unsigned length = length_base[symbol] + extra;

        unsigned distance_symbol;

        if (huffman_decode(reader, &distances, &distance_symbol, error, error_size) != 0)
            return -1;

        if (distance_symbol >= 30)
            return fail(error, error_size, "invalid distance symbol");

        extra = 0;

        if (distance_extra[distance_symbol] != 0 &&
            !bits_read(reader, distance_extra[distance_symbol], &extra))
            return fail(error, error_size, "truncated distance");

        const unsigned distance = distance_base[distance_symbol] + extra;

        if (distance > out->total)
            return fail(error, error_size, "distance before the start of the output");

        for (unsigned index = 0; index < length; ++index) {
            const unsigned char byte =
                out->window[(out->position + window_size - distance) &
                            (window_size - 1u)];

            if (output_byte(out, byte, error, error_size) != 0)
                return -1;
        }
    }
}

/* ---- gzip container -------------------------------------------------- */

static int read_byte(FILE* file, unsigned* value) {
    const int byte = fgetc(file);
    if (byte == EOF)
        return 0;

    *value = (unsigned) (byte & 0xff);

    return 1;
}

int pkg_gunzip(FILE* in, const struct pkg_gunzip_sink* sink, size_t max_output,
               char* error, size_t error_size) {
    if (sink == NULL || sink->write == NULL)
        return fail(error, error_size, "no decompression sink");

    if (error != NULL && error_size != 0)
        error[0] = '\0';

    unsigned header[10];

    for (unsigned index = 0; index < 10; ++index) {
        if (!read_byte(in, &header[index]))
            return fail(error, error_size, "truncated gzip header");
    }

    if (header[0] != 0x1f || header[1] != 0x8b)
        return fail(error, error_size, "not a gzip stream");

    if (header[2] != 8)
        return fail(error, error_size, "unsupported gzip compression method");

    const unsigned flags = header[3];

    if ((flags & 0x04u) != 0) { // FEXTRA
        unsigned low;
        unsigned high;

        if (!read_byte(in, &low) || !read_byte(in, &high))
            return fail(error, error_size, "truncated gzip extra field");

        unsigned remaining = ((high << 8) | low) & 0xffffu;

        while (remaining-- != 0) {
            unsigned discarded;

            if (!read_byte(in, &discarded))
                return fail(error, error_size, "truncated gzip extra field");
        }
    }

    if ((flags & 0x08u) != 0) { // FNAME
        unsigned value;

        do {
            if (!read_byte(in, &value))
                return fail(error, error_size, "truncated gzip file name");
        } while (value != 0);
    }

    if ((flags & 0x10u) != 0) { // FCOMMENT
        unsigned value;

        do {
            if (!read_byte(in, &value))
                return fail(error, error_size, "truncated gzip comment");
        } while (value != 0);
    }

    if ((flags & 0x02u) != 0) { // FHCRC
        unsigned low;
        unsigned high;

        if (!read_byte(in, &low) || !read_byte(in, &high))
            return fail(error, error_size, "truncated gzip header CRC");
    }

    struct bit_reader reader = {0};

    reader.file = in;

    struct output out = {0};

    out.sink  = sink;
    out.limit = max_output == 0 ? (size_t) -1 : max_output;

    unsigned final = 0;

    while (final == 0) {
        const int status = inflate_block(&reader, &out, error, error_size);
        if (status < 0)
            return -1;

        final = (unsigned) status;
    }

    if (output_flush(&out, error, error_size) != 0)
        return -1;

    // The trailer starts at the next byte boundary.  Read it through the same
    // bit reader: bits_fill() may already have buffered compressed-file bytes,
    // so touching `in` directly would skip them.
    bits_drop_to_byte(&reader);

    unsigned char trailer[8];

    for (unsigned index = 0; index < 8; ++index) {
        unsigned value;

        if (!bits_read(&reader, 8, &value))
            return fail(error, error_size, "truncated gzip trailer");

        trailer[index] = (unsigned char) value;
    }

    const uint32_t expected_crc = (uint32_t) trailer[0] | ((uint32_t) trailer[1] << 8) |
                                  ((uint32_t) trailer[2] << 16) |
                                  ((uint32_t) trailer[3] << 24);

    if (expected_crc != out.crc)
        return fail(error, error_size, "gzip CRC mismatch");

    const uint32_t expected_size = (uint32_t) trailer[4] | ((uint32_t) trailer[5] << 8) |
                                   ((uint32_t) trailer[6] << 16) |
                                   ((uint32_t) trailer[7] << 24);

    if (expected_size != (uint32_t) out.total)
        return fail(error, error_size, "gzip length mismatch");

    if (reader.position != reader.available || fgetc(in) != EOF)
        return fail(error, error_size, "trailing data after the gzip member");

    return 0;
}
