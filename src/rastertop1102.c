/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _DARWIN_C_SOURCE
#include <cups/raster.h>
#include <cups/cups.h>
#include "job.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "halftone.h"

/* The unchanged foo2zjs encoder is linked with its CLI entry point renamed. */
extern int Model, ResX, ResY, Bpp, OutputStartPlane, LogicalClip, IsCUPS;
extern int PaperCode, Copies, PageNum, EconoMode, PrintDensity, MediaCode, SourceCode;
extern long JbgOptions[5];
extern void end_doc(FILE *);
extern int pbm_page(unsigned char *, int, int, FILE *);

static void fail(const char *message)
{
    fprintf(stderr, "ERROR: P1102: %s\n", message);
    exit(1);
}

struct raster_input {
    int fd, reading_header, read_error;
    size_t header_size, header_bytes, last_request;
};
static ssize_t read_raster(void *context, unsigned char *buffer, size_t length)
{
    struct raster_input *input = context;
    if (input->reading_header) {
        if (!input->header_size) input->header_size = length;
        input->last_request = length;
    }
    ssize_t count;
    for (;;) {
        count = read(input->fd, buffer, length);
        if (count >= 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) break;
        if (errno != EINTR) {
            struct pollfd pending = {.fd = input->fd, .events = POLLIN};
            int ready;
            do { ready = poll(&pending, 1, -1); } while (ready < 0 && errno == EINTR);
            if (ready < 0) break;
        }
    }
    if (count < 0) input->read_error = 1;
    if (count > 0 && input->reading_header) input->header_bytes += (size_t)count;
    return count;
}

static int paper_code(const unsigned *size, unsigned nominal[2])
{
    static const unsigned papers[][3] = {
        {595, 842, 9}, {420, 595, 11}, {297, 420, 70},
        {612, 792, 1}, {612, 1008, 5}, {522, 756, 7}, {612, 936, 41},
        {284, 419, 43}, {567, 420, 69}, {297, 684, 20}, {279, 540, 37},
        {499, 709, 34}, {459, 649, 28}, {312, 624, 27}
    };
    for (unsigned i = 0; i < sizeof(papers) / sizeof(papers[0]); i++)
        if (size[0] >= papers[i][0] - 1 && size[0] <= papers[i][0] + 1 &&
            size[1] >= papers[i][1] - 1 && size[1] <= papers[i][1] + 1) {
            nominal[0] = papers[i][0]; nominal[1] = papers[i][1];
            return papers[i][2];
        }
    if (size[0] >= 216 && size[0] <= 612 && size[1] >= 360 && size[1] <= 1008) return 0;
    fail("Paper must be between 76.2 x 127 mm and 215.9 x 355.6 mm.");
    return 0;
}

static int integer_option(cups_option_t *options, int count, const char *name, int fallback, int minimum, int maximum)
{
    const char *value = cupsGetOption(name, count, options);
    if (!value) return fallback;
    char *end; long parsed = strtol(value, &end, 10);
    if (!*value || *end || parsed < minimum || parsed > maximum) fail("Invalid numeric print option.");
    return (int)parsed;
}
static int bool_option(cups_option_t *options, int count, const char *name)
{
    const char *value = cupsGetOption(name, count, options);
    if (!value || !strcasecmp(value, "False")) return 0;
    if (!strcasecmp(value, "True")) return 1;
    fail("Invalid boolean print option."); return 0;
}

/* Inputs are either the already rendered printable image or a bitmap of the
   complete physical sheet. Only the latter can legitimately exceed its box. */
static double sheet_points(unsigned integer_size, float fractional_size)
{
    if (!fractional_size) return integer_size;
    if (!isfinite(fractional_size) || fabs(fractional_size - integer_size) > 1)
        fail("Invalid physical page size.");
    return fractional_size;
}

static int sheet_dimension_matches(unsigned pixels, unsigned points, float fractional)
{
    const double dots_per_point = 600.0 / 72;
    if (fractional && fabs(pixels - fractional * dots_per_point) <= 1) return 1;
    /* Integer-only headers can round or truncate points. PWG A4, for
       example, describes 4960 x 7015 pixels with 595 x 841 points. */
    double delta = pixels - points * dots_per_point;
    return fractional ? fabs(delta) <= 1 :
           delta >= -0.5 * dots_per_point - 1 && delta < dots_per_point + 1;
}

static unsigned ink_at(const unsigned char *row, unsigned x, unsigned bits, int white)
{
    unsigned ink = bits == 1 ? ((row[x / 8] >> (7 - x % 8)) & 1) * 255 : row[x];
    return white ? 255 - ink : ink;
}

/* A shrinking source pixel overlaps at most two destination cells on each
   axis. All overlap lengths are integers in a shared coordinate grid. */
struct span { unsigned index, first; };
static struct span pixel_span(unsigned pixel, unsigned source, unsigned target)
{
    unsigned start = pixel * target, index = start / source;
    unsigned first = (index + 1) * source - start;
    return (struct span){index, first < target ? first : target};
}

static void gray_coverage(const unsigned char *row, int white, unsigned source_width,
                          const struct span *columns, unsigned fit_width, unsigned *sums)
{
    memset(sums, 0, fit_width * sizeof(*sums));
    for (unsigned x = 0; x < source_width; x++) {
        unsigned ink = white ? 255 - row[x] : row[x];
        struct span span = columns[x];
        sums[span.index] += ink * span.first;
        if (span.first < fit_width) sums[span.index + 1] += ink * (fit_width - span.first);
    }
}

int main(int argc, char **argv)
{
    if (argc != 6 && argc != 7)
        fail("Expected job-id user title copies options [raster-file].");
    cups_option_t *options = NULL;
    int option_count = cupsParseOptions(argv[5], 0, &options);
    EconoMode = bool_option(options, option_count, "EconoMode");
    PrintDensity = integer_option(options, option_count, "pjlDensity", 3, 1, 5);
    int recovery = bool_option(options, option_count, "pjlJamRecovery");
    /* Pixel shifts stay inside the existing white reserve, preserving every dot. */
    int shift_x = integer_option(options, option_count, "P1102ShiftX", 0, -15, 68);
    int shift_y = integer_option(options, option_count, "P1102ShiftY", 0, -31, 0);
    int fd = argc == 7 ? open(argv[6], O_RDONLY) : STDIN_FILENO;
    if (fd < 0) fail("Cannot open raster input.");
    struct raster_input input = {.fd = fd};
    cups_raster_t *raster = cupsRasterOpenIO(read_raster, &input, CUPS_RASTER_READ);
    if (!raster) fail("Cannot read CUPS raster input.");

    Model = 2;                 /* HP Pro P1102 dialect */
    ResX = 600;
    ResY = 400;                /* HP FastRes 600 wire mode; raster stays 600 dpi. */
    Bpp = 2;                   /* Four exposure levels per 600 dpi pixel. */
    OutputStartPlane = 0;
    LogicalClip = 0;
    IsCUPS = 1;
    JbgOptions[3] = 0;          /* This printer requires JBIG MX = 0. */
    cups_page_header2_t h;

    for (;;) {
        input.reading_header = 1;
        input.header_bytes = input.last_request = 0;
        unsigned have_header = cupsRasterReadHeader2(raster, &h);
        input.reading_header = 0;
        if (!have_header) {
            /* Buffered compression can consume part of a header before the
               callback sees EOF. Clean EOF requests an entire new header. */
            if (input.read_error) fail("Cannot read raster input.");
            if (input.header_bytes || input.last_request != input.header_size)
                fail("Truncated raster header; job was not completed.");
            break;
        }
        if (h.HWResolution[0] != 600 || h.HWResolution[1] != 600 ||
            h.cupsColorOrder != CUPS_ORDER_CHUNKED ||
            (h.cupsColorSpace != CUPS_CSPACE_K && h.cupsColorSpace != CUPS_CSPACE_W) ||
            (h.cupsBitsPerPixel != 1 && h.cupsBitsPerPixel != 8) ||
            h.cupsBitsPerColor != h.cupsBitsPerPixel || h.Duplex)
            fail("Expected simplex, 600x600 dpi, 1-bit or 8-bit grayscale raster.");
        unsigned nominal[2] = {h.PageSize[0], h.PageSize[1]};
        PaperCode = paper_code(h.PageSize, nominal);
        if (h.cupsCompression != 0 && h.cupsCompression != 1 && h.cupsCompression != 401)
            fail("Unsupported print quality.");
        ResY = h.cupsCompression == 1 ? 600 : 400;
        static const unsigned media[] = {1, 2, 258, 282, 262, 283, 265, 513, 267, 514, 515, 512, 260, 516, 263, 273};
        MediaCode = h.cupsMediaType ? (int)h.cupsMediaType : 1;
        unsigned media_index = 0;
        while (media_index < sizeof(media) / sizeof(media[0]) && media[media_index] != (unsigned)MediaCode) ++media_index;
        if (media_index == sizeof(media) / sizeof(media[0])) fail("Unsupported paper type.");
        SourceCode = h.MediaPosition ? (int)h.MediaPosition : 7;
        if (SourceCode != 4 && SourceCode != 7) fail("Unsupported paper source.");
        double sheet[] = {sheet_points(h.PageSize[0], h.cupsPageSize[0]),
                          sheet_points(h.PageSize[1], h.cupsPageSize[1])};
        if (h.ImagingBoundingBox[0] > h.ImagingBoundingBox[2] ||
            h.ImagingBoundingBox[1] > h.ImagingBoundingBox[3] ||
            h.ImagingBoundingBox[2] > h.PageSize[0] ||
            h.ImagingBoundingBox[3] > h.PageSize[1])
            fail("Invalid printable area.");
        /* Quartz retains fractional PPD margins only in the Raster v2 fields. */
        double box[4];
        int fractional_box = 0;
        for (unsigned i = 0; i < 4; i++)
            if (h.cupsImagingBBox[i] != 0) fractional_box = 1;
        for (unsigned i = 0; i < 4; i++) {
            box[i] = fractional_box ? h.cupsImagingBBox[i] : h.ImagingBoundingBox[i];
            if (!isfinite(box[i]) || box[i] < 0 || box[i] > fmax(sheet[i % 2], h.PageSize[i % 2]))
                fail("Invalid printable area.");
        }
        if (box[0] >= box[2] || box[1] >= box[3])
            fail("Invalid printable area.");
        unsigned max_width = (unsigned)ceil(
            (box[2] - box[0]) * 600.0 / 72);
        unsigned max_height = (unsigned)ceil(
            (box[3] - box[1]) * 600.0 / 72);
        unsigned width = h.cupsWidth, height = h.cupsHeight;
        /* P1102's upstream 0.16 inch engine clip is 96 dots at 600 dpi.
           Use our calibrated PPD's more conservative margins for fitting.
           Keep compatible, already printable rasters at their native size. */
        const double ppd_margin = 16.25, dots_per_point = 600.0 / 72;
        int whole_sheet = sheet_dimension_matches(width, h.PageSize[0], h.cupsPageSize[0]) &&
                          sheet_dimension_matches(height, h.PageSize[1], h.cupsPageSize[1]);
        int ppd_box = fabs(box[0] - ppd_margin) <= 1 && fabs(box[1] - ppd_margin) <= 1 &&
                      fabs(h.PageSize[0] - box[2] - ppd_margin) <= 1 &&
                      fabs(h.PageSize[1] - box[3] - ppd_margin) <= 1;
        int full_box = box[0] == 0 && box[1] == 0 &&
                       fabs(box[2] - sheet[0]) <= 1 && fabs(box[3] - sheet[1]) <= 1;
        if (!width || !height ||
            ((width > max_width || height > max_height) && !(whole_sheet && (ppd_box || full_box))) ||
            h.cupsBytesPerLine < (h.cupsWidth * h.cupsBitsPerPixel + 7) / 8 ||
            h.cupsBytesPerLine > width * 8 || h.NumCopies > 999)
            fail("Invalid raster dimensions, margins or copy count.");
        /* Calibrated to the mean of three identical A4 prints. The padded A4
           canvas stays unchanged; other sizes reserve enough rows for all ink.
           Screen phase stays anchored to the input image, not the padding. */
        const unsigned horizontal_padding = 83, vertical_padding = 31;
        unsigned left_padding = (unsigned)(15 + shift_x), top_padding = (unsigned)(31 + shift_y);
        unsigned fit_width = width, fit_height = height;
        struct span *columns = NULL;
        unsigned *sums = NULL;
        uint64_t *coverage = NULL;
        unsigned char *fitted_row = NULL;
        int fills_box = fabs(width - (box[2] - box[0]) * dots_per_point) <= 1 &&
                        fabs(height - (box[3] - box[1]) * dots_per_point) <= 1;
        int exceeds_engine = width > ceil(sheet[0] * dots_per_point - 192) ||
                             height > ceil(sheet[1] * dots_per_point - 192);
        if (whole_sheet || (fills_box && exceeds_engine)) {
            width = (unsigned)lround((nominal[0] - 2 * ppd_margin) * dots_per_point);
            height = (unsigned)lround((nominal[1] - 2 * ppd_margin) * dots_per_point);
            double scale = fmin((double)width / h.cupsWidth, (double)height / h.cupsHeight);
            fit_width = (unsigned)fmax(1, lround(h.cupsWidth * scale));
            fit_height = (unsigned)fmax(1, lround(h.cupsHeight * scale));
            left_padding += (width - fit_width) / 2;
            top_padding += (height - fit_height) / 2;
            columns = malloc(h.cupsWidth * sizeof(*columns));
            fitted_row = calloc(fit_width, 1);
            if (!columns || !fitted_row) fail("Cannot allocate fitted row.");
            for (unsigned x = 0; x < h.cupsWidth; x++)
                columns[x] = pixel_span(x, h.cupsWidth, fit_width);
            if (h.cupsBitsPerPixel == 8) {
                sums = malloc(fit_width * sizeof(*sums));
                coverage = calloc(fit_width, sizeof(*coverage));
                if (!sums || !coverage) fail("Cannot allocate grayscale coverage row.");
            }
        }
        width += horizontal_padding;
        /* HP pads the final raster band to 12 rows; extra rows remain white. */
        height = (height + vertical_padding + 11) / 12 * 12;
        size_t stride = ((width * 2 + 127) / 128) * 16;
        unsigned char *bitmap = calloc(height, stride);
        unsigned char *row = malloc(h.cupsBytesPerLine);
        if (!bitmap || !row) fail("Cannot allocate page buffer.");
        int white = h.cupsColorSpace == CUPS_CSPACE_W;
        for (unsigned y = 0; y < h.cupsHeight; y++) {
            if (cupsRasterReadPixels(raster, row, h.cupsBytesPerLine) != h.cupsBytesPerLine)
                fail("Truncated raster page; job was not completed.");
            unsigned image_y = y;
            if (fitted_row) {
                struct span span = pixel_span(y, h.cupsHeight, fit_height);
                image_y = span.index;
                int complete = (y + 1) * fit_height / h.cupsHeight != image_y;
                if (coverage) {
                    gray_coverage(row, white, h.cupsWidth, columns, fit_width, sums);
                    uint64_t area = (uint64_t)h.cupsWidth * h.cupsHeight;
                    for (unsigned x = 0; x < fit_width; x++) {
                        coverage[x] += (uint64_t)sums[x] * span.first;
                        if (complete) {
                            fitted_row[x] = (unsigned char)((coverage[x] + area / 2) / area);
                            coverage[x] = (uint64_t)sums[x] * (fit_height - span.first);
                        }
                    }
                } else {
                    /* Binary line art retains even a single black source dot. */
                    for (unsigned x = 0; x < h.cupsWidth; x++)
                        if (ink_at(row, x, 1, white)) fitted_row[columns[x].index] = 255;
                }
                if (!complete) continue;
            }
            for (unsigned x = 0; x < fit_width; x++) {
                unsigned ink = fitted_row ? fitted_row[x] : ink_at(row, x, h.cupsBitsPerPixel, white);
                const unsigned char *threshold = exposure_threshold[image_y % 12][x % 12];
                unsigned level = (ink >= threshold[0]) +
                    (ink >= threshold[1]) + (ink >= threshold[2]);
                unsigned output_x = x + left_padding;
                bitmap[(image_y + top_padding) * stride + output_x / 4] |=
                    level << (6 - (output_x % 4) * 2);
            }
            if (fitted_row) memset(fitted_row, 0, fit_width);
        }
        free(fitted_row);
        free(coverage);
        free(sums);
        free(columns);
        free(row);
        Copies = h.NumCopies ? (int)h.NumCopies : 1;
        if (PageNum == 0) p1102_start_job(stdout, PrintDensity, EconoMode, recovery);
        ++PageNum;
        pbm_page(bitmap, (int)width * 2, (int)height, stdout);
        free(bitmap);
        if (ferror(stdout)) fail("Cannot write printer data.");
    }
    if (!PageNum) fail("Empty or invalid raster job.");
    const char *raster_error = cupsRasterErrorString();
    if (raster_error && *raster_error) fail(raster_error);
    end_doc(stdout);
    if (fflush(stdout) || ferror(stdout)) fail("Cannot finish printer data.");
    cupsFreeOptions(option_count, options);
    cupsRasterClose(raster);
    if (fd != STDIN_FILENO) close(fd);
    return 0;
}
