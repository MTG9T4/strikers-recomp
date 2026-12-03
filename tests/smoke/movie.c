/* SPDX-License-Identifier: GPL-3.0-or-later
 * POSIX Media Foundation bridge regression. Run with a synthetic 64x48 VP9/Vorbis WebM
 * under 8 KiB, linked to runtime/services/mf_ffmpeg.c and the host's FFmpeg libraries. */
#include "plat.h"
#include "plat/mfapi.h"
#include <assert.h>

static void check_sample(IMFSourceReader *reader, DWORD stream, DWORD expected) {
    for (unsigned attempt = 0; attempt < 30; attempt++) {
        DWORD actual = 0, flags = 0, len = 0;
        LONGLONG timestamp = 0;
        IMFSample *sample = NULL;
        assert(SUCCEEDED(IMFSourceReader_ReadSample(reader, stream, 0, &actual, &flags, &timestamp, &sample)));
        assert(!(flags & MF_SOURCE_READERF_ENDOFSTREAM));
        if (!sample) continue;
        IMFMediaBuffer *buffer = NULL;
        BYTE *pixels = NULL;
        assert(SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &buffer)));
        assert(SUCCEEDED(IMFMediaBuffer_Lock(buffer, &pixels, NULL, &len)));
        assert(pixels && len && (!expected || len == expected));
        IMFMediaBuffer_Unlock(buffer);
        IMFMediaBuffer_Release(buffer);
        IMFSample_Release(sample);
        return;
    }
    assert(0 && "No decoded sample");
}
int main(int argc, char **argv) {
    assert(argc == 2);
    FILE *file = fopen(argv[1], "rb");
    assert(file);
    BYTE bytes[8192];
    size_t size = fread(bytes, 1, sizeof bytes, file);
    assert(size && feof(file));
    fclose(file);
    IStream *memory = SHCreateMemStream(bytes, (UINT)size);
    IMFByteStream *stream = NULL;
    IMFSourceReader *reader = NULL;
    assert(memory && SUCCEEDED(MFCreateMFByteStreamOnStream(memory, &stream)));
    IStream_Release(memory);
    assert(SUCCEEDED(MFCreateSourceReaderFromByteStream(stream, NULL, &reader)));
    IMFByteStream_Release(stream);
    assert(IMFSourceReader_SetStreamSelection(reader, 0xfffffff0u, TRUE) == MF_E_INVALIDSTREAMNUMBER);
    assert(SUCCEEDED(IMFSourceReader_SetStreamSelection(reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE)));
    assert(SUCCEEDED(IMFSourceReader_SetStreamSelection(reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE)));
    check_sample(reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 64 * 48 * 3 / 2);
    check_sample(reader, MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0);
    IMFSourceReader_Release(reader);
    puts("Decoded VP9 video to NV12 and Vorbis audio from the WebM fixture");
}
