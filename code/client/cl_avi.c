/*
===========================================================================
Copyright (C) 2005-2006 Tim Angus

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
#include "client.h"
#include "snd_local.h"

#define INDEX_FILE_EXTENSION ".index.dat"

#define MAX_RIFF_CHUNKS 16

typedef struct audioFormat_s {
    int rate;
    int format;
    int channels;
    int bits;

    int sampleSize;
    int totalBytes;
} audioFormat_t;

typedef struct aviFileData_s {
    qboolean fileOpen;
    fileHandle_t f;
    char fileName[MAX_QPATH];
    int fileSize;
    int moviOffset;
    int moviSize;

    fileHandle_t idxF;
    int numIndices;

    void* pipe;
    qboolean pipeFailed;

    void* encoder;
    qboolean encoderFailed;
    int encoderRate;
    double resamplePos;
    int resampleCount;

    int frameRate;
    int framePeriod;
    int width, height;
    int numVideoFrames;
    int maxRecordSize;
    qboolean motionJpeg;
    int frameFormat; /* VIDEOFRAME_BGR, or VIDEOFRAME_I420 into ffmpeg (cl_aviPipeYUV) */

    qboolean audio;
    audioFormat_t a;
    int numAudioFrames;

    int chunkStack[MAX_RIFF_CHUNKS];
    int chunkStackTop;

    byte *cBuffer, *eBuffer;

    int subFrame;      /* motion blur: sub-frame of the video frame drawn last */
    int numSubFrames;  /* cl_aviMotionBlur, latched at each video frame */
    float shutter;     /* cl_aviShutter / 360, latched with it */
    int window;        /* cl_aviShutterWindow, latched with it */
    float weightSum;   /* sum of the window's weights over the sub-frames */
    float stepFrac;    /* part of the frame interval this client frame advances */
    qboolean blurWarned;
} aviFileData_t;

static aviFileData_t afd;

#define MAX_AVI_BUFFER 2048

static byte buffer[MAX_AVI_BUFFER];
static int bufIndex;

static ID_INLINE void SafeFS_Write(const void* buffer, int len, fileHandle_t f) {
    if (FS_Write(buffer, len, f) < len)
        Com_Error(ERR_DROP, "Failed to write avi file");
}

static char cl_videoHome[MAX_OSPATH];

static void CL_AviOut(const void* data, int len) {
    if (afd.pipe) {
        if (!afd.pipeFailed && !Sys_PipeWrite(afd.pipe, data, len)) {
            afd.pipeFailed = qtrue;
            Cbuf_AddText("stopvideo\n");
        }
        return;
    }
    SafeFS_Write(data, len, afd.f);
}

static ID_INLINE void WRITE_STRING(const char* s) {
    Com_Memcpy(&buffer[bufIndex], s, strlen(s));
    bufIndex += strlen(s);
}

static ID_INLINE void WRITE_4BYTES(int x) {
    buffer[bufIndex + 0] = (byte)((x >> 0) & 0xFF);
    buffer[bufIndex + 1] = (byte)((x >> 8) & 0xFF);
    buffer[bufIndex + 2] = (byte)((x >> 16) & 0xFF);
    buffer[bufIndex + 3] = (byte)((x >> 24) & 0xFF);
    bufIndex += 4;
}

static ID_INLINE void WRITE_2BYTES(int x) {
    buffer[bufIndex + 0] = (byte)((x >> 0) & 0xFF);
    buffer[bufIndex + 1] = (byte)((x >> 8) & 0xFF);
    bufIndex += 2;
}

static ID_INLINE void START_CHUNK(const char* s) {
    if (afd.chunkStackTop == MAX_RIFF_CHUNKS) {
        Com_Error(ERR_DROP, "ERROR: Top of chunkstack breached");
    }

    afd.chunkStack[afd.chunkStackTop] = bufIndex;
    afd.chunkStackTop++;
    WRITE_STRING(s);
    WRITE_4BYTES(0);
}

static ID_INLINE void END_CHUNK(void) {
    int endIndex = bufIndex;

    if (afd.chunkStackTop <= 0) {
        Com_Error(ERR_DROP, "ERROR: Bottom of chunkstack breached");
    }

    afd.chunkStackTop--;
    bufIndex = afd.chunkStack[afd.chunkStackTop];
    bufIndex += 4;
    WRITE_4BYTES(endIndex - bufIndex - 4);
    bufIndex = endIndex;
    bufIndex = PAD(bufIndex, 2);
}

void CL_WriteAVIHeader(void) {
    bufIndex = 0;
    afd.chunkStackTop = 0;

    START_CHUNK("RIFF");
    {
        WRITE_STRING("AVI ");
        {
            START_CHUNK("LIST");
            {
                WRITE_STRING("hdrl");
                WRITE_STRING("avih");
                WRITE_4BYTES(56);
                WRITE_4BYTES(afd.framePeriod);
                WRITE_4BYTES(afd.maxRecordSize *
                             afd.frameRate);
                WRITE_4BYTES(0);
                WRITE_4BYTES(afd.pipe ? 0x100 : 0x110);
                WRITE_4BYTES(afd.numVideoFrames);
                WRITE_4BYTES(0);

                if (afd.audio)
                    WRITE_4BYTES(2);
                else
                    WRITE_4BYTES(1);

                WRITE_4BYTES(afd.maxRecordSize);
                WRITE_4BYTES(afd.width);
                WRITE_4BYTES(afd.height);
                WRITE_4BYTES(0);
                WRITE_4BYTES(0);
                WRITE_4BYTES(0);
                WRITE_4BYTES(0);

                START_CHUNK("LIST");
                {
                    WRITE_STRING("strl");
                    WRITE_STRING("strh");
                    WRITE_4BYTES(56);
                    WRITE_STRING("vids");

                    if (afd.motionJpeg)
                        WRITE_STRING("MJPG");
                    else if (afd.frameFormat == VIDEOFRAME_I420)
                        WRITE_STRING("I420");
                    else
                        WRITE_4BYTES(0);

                    WRITE_4BYTES(0);
                    WRITE_4BYTES(0);
                    WRITE_4BYTES(0);

                    WRITE_4BYTES(1);
                    WRITE_4BYTES(afd.frameRate);
                    WRITE_4BYTES(0);
                    WRITE_4BYTES(afd.numVideoFrames);

                    WRITE_4BYTES(afd.maxRecordSize);
                    WRITE_4BYTES(-1);
                    WRITE_4BYTES(0);
                    WRITE_2BYTES(0);
                    WRITE_2BYTES(0);
                    WRITE_2BYTES(afd.width);
                    WRITE_2BYTES(afd.height);

                    WRITE_STRING("strf");
                    WRITE_4BYTES(40);
                    WRITE_4BYTES(40);
                    WRITE_4BYTES(afd.width);
                    WRITE_4BYTES(afd.height);
                    WRITE_2BYTES(1);
                    WRITE_2BYTES(afd.frameFormat == VIDEOFRAME_I420 ? 12 : 24);

                    if (afd.motionJpeg)
                    {
                        WRITE_STRING("MJPG");
                        WRITE_4BYTES(afd.width *
                                     afd.height);
                    } else if (afd.frameFormat == VIDEOFRAME_I420) {
                        /* planar 4:2:0, already BT.709 limited range: ffmpeg only encodes it */
                        WRITE_STRING("I420");
                        WRITE_4BYTES(afd.width * afd.height * 3 / 2);
                    } else {
                        WRITE_4BYTES(0);
                        WRITE_4BYTES(afd.width *
                                     afd.height * 3);
                    }

                    WRITE_4BYTES(0);
                    WRITE_4BYTES(0);
                    WRITE_4BYTES(0);
                    WRITE_4BYTES(0);
                }
                END_CHUNK();

                if (afd.audio) {
                    START_CHUNK("LIST");
                    {
                        WRITE_STRING("strl");
                        WRITE_STRING("strh");
                        WRITE_4BYTES(56);
                        WRITE_STRING("auds");
                        WRITE_4BYTES(0);
                        WRITE_4BYTES(0);
                        WRITE_4BYTES(0);
                        WRITE_4BYTES(0);

                        WRITE_4BYTES(afd.a.sampleSize);
                        WRITE_4BYTES(afd.a.sampleSize *
                                     afd.a.rate);
                        WRITE_4BYTES(0);
                        WRITE_4BYTES(afd.a.totalBytes /
                                     afd.a.sampleSize);

                        WRITE_4BYTES(0);
                        WRITE_4BYTES(-1);
                        WRITE_4BYTES(afd.a.sampleSize);
                        WRITE_2BYTES(0);
                        WRITE_2BYTES(0);
                        WRITE_2BYTES(0);
                        WRITE_2BYTES(0);

                        WRITE_STRING("strf");
                        WRITE_4BYTES(18);
                        WRITE_2BYTES(afd.a.format);
                        WRITE_2BYTES(afd.a.channels);
                        WRITE_4BYTES(afd.a.rate);
                        WRITE_4BYTES(afd.a.sampleSize *
                                     afd.a.rate);
                        WRITE_2BYTES(afd.a.sampleSize);
                        WRITE_2BYTES(afd.a.bits);
                        WRITE_2BYTES(0);
                    }
                    END_CHUNK();
                }
            }
            END_CHUNK();

            afd.moviOffset = bufIndex;

            START_CHUNK("LIST");
            {
                WRITE_STRING("movi");
            }
        }
    }
}

static void CL_VideoAudioFormat(void) {
    afd.a.rate = dma.speed;
    afd.a.format = WAV_FORMAT_PCM;
    afd.a.channels = dma.channels;
    afd.a.bits = dma.samplebits;
    afd.a.sampleSize = (afd.a.bits / 8) * afd.a.channels;

    if (!Cvar_VariableIntegerValue("s_initsound")) {
        afd.audio = qfalse;
    } else if (afd.a.bits != 16 || afd.a.channels != 2) {
        Com_Printf(S_COLOR_YELLOW "WARNING: Audio format of %d bit/%d channels not supported",
                   afd.a.bits, afd.a.channels);
        afd.audio = qfalse;
    } else {
        afd.audio = qtrue;
    }
}

static qboolean CL_OpenAVIForWriting(const char* fileName, void* pipe, int frameFormat) {
    if (afd.fileOpen)
        return qfalse;

    Com_Memset(&afd, 0, sizeof(aviFileData_t));

    if (cl_videoFrameRate->integer <= 0) {
        Com_Printf(S_COLOR_RED "cl_videoFrameRate must be >= 1\n");
        return qfalse;
    }

    afd.pipe = pipe;
    afd.frameFormat = pipe ? frameFormat : VIDEOFRAME_BGR;
    if (!pipe) {
        if ((afd.f = FS_FOpenFileWrite(fileName)) <= 0)
            return qfalse;

        if ((afd.idxF = FS_FOpenFileWrite(
                 va("%s" INDEX_FILE_EXTENSION, fileName))) <= 0) {
            FS_FCloseFile(afd.f);
            return qfalse;
        }
    }

    Q_strncpyz(afd.fileName, fileName, MAX_QPATH);

    afd.frameRate = cl_videoFrameRate->integer;
    afd.framePeriod = (int)(1000000.0f / afd.frameRate);
    afd.width = cls.glconfig.vidWidth;
    afd.height = cls.glconfig.vidHeight;

    if (cl_aviMotionJpeg->integer && !pipe)
        afd.motionJpeg = qtrue;
    else
        afd.motionJpeg = qfalse;

#define MAX_PACK_LEN 16
    afd.cBuffer = Z_Malloc((afd.width * 4 + MAX_PACK_LEN - 1) * afd.height + MAX_PACK_LEN - 1);
    afd.eBuffer = Z_Malloc(PAD(afd.width * 3, AVI_LINE_PADDING) * afd.height);

    CL_VideoAudioFormat();

    CL_WriteAVIHeader();

    CL_AviOut(buffer, bufIndex);
    afd.fileSize = bufIndex;

    if (!pipe) {
        bufIndex = 0;
        START_CHUNK("idx1");
        SafeFS_Write(buffer, bufIndex, afd.idxF);
    }

    afd.moviSize = 4;
    afd.fileOpen = qtrue;
    com_uncappedFrames = qtrue;
    Cvar_Set("cl_videoRecording", "1");

    return qtrue;
}

static qboolean CL_CheckFileSize(int bytesToAdd) {
    unsigned int newFileSize;

    if (afd.pipe)
        return qfalse;

    newFileSize =
        afd.fileSize +
        bytesToAdd +
        (afd.numIndices * 16) +
        4;

    if (newFileSize > INT_MAX) {
        CL_CloseAVI();

        CL_OpenAVIForWriting(va("%s_", afd.fileName), NULL, VIDEOFRAME_BGR);

        return qtrue;
    }

    return qfalse;
}

void CL_WriteAVIVideoFrame(const byte* imageBuffer, int size) {
    int chunkOffset = afd.fileSize - afd.moviOffset - 8;
    int chunkSize = 8 + size;
    int paddingSize = PADLEN(size, 2);
    byte padding[4] = {0};

    if (CL_DemoWindowTakeFrame(imageBuffer, size))
        return;

    if (!afd.fileOpen)
        return;

    if (afd.encoder) {
        int stride = PAD(afd.width * 3, AVI_LINE_PADDING);

        if (!afd.encoderFailed &&
            (size < stride * afd.height || !Sys_VideoFrame(afd.encoder, imageBuffer, stride, afd.height))) {
            afd.encoderFailed = qtrue;
            Cbuf_AddText("stopvideo\n");
        }
        afd.numVideoFrames++;
        return;
    }

    if (CL_CheckFileSize(8 + size + 2))
        return;

    bufIndex = 0;
    WRITE_STRING("00dc");
    WRITE_4BYTES(size);

    CL_AviOut(buffer, 8);
    CL_AviOut(imageBuffer, size);
    CL_AviOut(padding, paddingSize);
    afd.fileSize += (chunkSize + paddingSize);

    afd.numVideoFrames++;
    afd.moviSize += (chunkSize + paddingSize);

    if (afd.pipe) {
        afd.fileSize = afd.moviSize = 0;
        return;
    }

    if (size > afd.maxRecordSize)
        afd.maxRecordSize = size;

    bufIndex = 0;
    WRITE_STRING("00dc");
    WRITE_4BYTES(0x00000010);
    WRITE_4BYTES(chunkOffset);
    WRITE_4BYTES(size);
    SafeFS_Write(buffer, 16, afd.idxF);

    afd.numIndices++;
}

#define PCM_BUFFER_SIZE 44100
#define RESAMPLE_BLOCK 2048
#define RESAMPLE_HALF 32
#define RESAMPLE_PHASES 512
#define RESAMPLE_FIFO 8192
#define RESAMPLE_CUTOFF 0.9
#define RESAMPLE_BETA 8.6

static float resampleTable[RESAMPLE_PHASES + 1][RESAMPLE_HALF * 2];
static short resampleFifo[(RESAMPLE_FIFO + RESAMPLE_HALF * 2) * 2];
static double resampleBuilt;

static double CL_VideoBessel(double x) {
    double sum = 1.0, term = 1.0;
    int k;

    for (k = 1; k < 32; k++) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}

static void CL_VideoResampleTable(double cutoff) {
    int p, k;

    for (p = 0; p <= RESAMPLE_PHASES; p++) {
        double sum = 0.0;

        for (k = 0; k < RESAMPLE_HALF * 2; k++) {
            double d = (k - (RESAMPLE_HALF - 1)) - (double)p / RESAMPLE_PHASES;
            double u = d / RESAMPLE_HALF;
            double x = M_PI * cutoff * d;
            double h = fabs(x) < 1e-9 ? cutoff : cutoff * sin(x) / x;

            h *= fabs(u) < 1.0 ? CL_VideoBessel(RESAMPLE_BETA * sqrt(1.0 - u * u)) / CL_VideoBessel(RESAMPLE_BETA) : 0.0;
            resampleTable[p][k] = (float)h;
            sum += h;
        }
        for (k = 0; k < RESAMPLE_HALF * 2; k++) {
            resampleTable[p][k] = (float)(resampleTable[p][k] / sum);
        }
    }
    resampleBuilt = cutoff;
}

static void CL_VideoResampleStart(void) {
    double cutoff = RESAMPLE_CUTOFF * MIN(1.0, (double)afd.encoderRate / afd.a.rate);

    if (resampleBuilt != cutoff) {
        CL_VideoResampleTable(cutoff);
    }
    Com_Memset(resampleFifo, 0, sizeof(resampleFifo));
    afd.resampleCount = RESAMPLE_HALF - 1;
    afd.resamplePos = RESAMPLE_HALF - 1;
}

static short CL_VideoClampSample(float v) {
    int s = (int)floorf(v + 0.5f);

    return (short)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
}

static void CL_VideoAudioOut(const short* pcm, int count) {
    if (!afd.encoderFailed && !Sys_VideoAudio(afd.encoder, pcm, count)) {
        afd.encoderFailed = qtrue;
        Cbuf_AddText("stopvideo\n");
    }
}

static void CL_VideoResample(const short* in, int count) {
    static short out[RESAMPLE_BLOCK * 2];
    double step = (double)afd.a.rate / afd.encoderRate;
    int n = 0;

    if (afd.a.rate == afd.encoderRate) {
        CL_VideoAudioOut(in, count);
        afd.numAudioFrames++;
        return;
    }
    while (count > 0) {
        int take = MIN(count, RESAMPLE_FIFO + RESAMPLE_HALF * 2 - afd.resampleCount);
        int drop;

        Com_Memcpy(resampleFifo + afd.resampleCount * 2, in, take * 4);
        afd.resampleCount += take;
        in += take * 2;
        count -= take;
        while (afd.resamplePos + RESAMPLE_HALF < afd.resampleCount) {
            int i = (int)afd.resamplePos;
            const float* h = resampleTable[(int)((afd.resamplePos - i) * RESAMPLE_PHASES + 0.5)];
            const short* s = resampleFifo + (i - (RESAMPLE_HALF - 1)) * 2;
            float l = 0.0f, r = 0.0f;
            int k;

            for (k = 0; k < RESAMPLE_HALF * 2; k++) {
                l += h[k] * s[k * 2];
                r += h[k] * s[k * 2 + 1];
            }
            out[n * 2] = CL_VideoClampSample(l);
            out[n * 2 + 1] = CL_VideoClampSample(r);
            afd.resamplePos += step;
            if (++n == RESAMPLE_BLOCK) {
                CL_VideoAudioOut(out, n);
                n = 0;
            }
        }
        drop = (int)afd.resamplePos - (RESAMPLE_HALF - 1);
        if (drop > 0) {
            memmove(resampleFifo, resampleFifo + drop * 2, (afd.resampleCount - drop) * 4);
            afd.resampleCount -= drop;
            afd.resamplePos -= drop;
        }
    }
    if (n) {
        CL_VideoAudioOut(out, n);
    }
    afd.numAudioFrames++;
}

void CL_WriteAVIAudioFrame(const byte* pcmBuffer, int size) {
    static byte pcmCaptureBuffer[PCM_BUFFER_SIZE] = {0};
    static int bytesInBuffer = 0;

    if (!afd.audio)
        return;

    if (!afd.fileOpen)
        return;

    if (afd.encoder) {
        CL_VideoResample((const short*)pcmBuffer, size / afd.a.sampleSize);
        return;
    }

    if (CL_CheckFileSize(8 + bytesInBuffer + size + 2))
        return;

    if (bytesInBuffer + size > PCM_BUFFER_SIZE) {
        Com_Printf(S_COLOR_YELLOW
                   "WARNING: Audio capture buffer overflow -- truncating\n");
        size = PCM_BUFFER_SIZE - bytesInBuffer;
    }

    Com_Memcpy(&pcmCaptureBuffer[bytesInBuffer], pcmBuffer, size);
    bytesInBuffer += size;

    if (bytesInBuffer >= (int)ceil((float)afd.a.rate / (float)afd.frameRate) *
                             afd.a.sampleSize) {
        int chunkOffset = afd.fileSize - afd.moviOffset - 8;
        int chunkSize = 8 + bytesInBuffer;
        int paddingSize = PADLEN(bytesInBuffer, 2);
        byte padding[4] = {0};

        bufIndex = 0;
        WRITE_STRING("01wb");
        WRITE_4BYTES(bytesInBuffer);

        CL_AviOut(buffer, 8);
        CL_AviOut(pcmCaptureBuffer, bytesInBuffer);
        CL_AviOut(padding, paddingSize);
        afd.fileSize += (chunkSize + paddingSize);

        afd.numAudioFrames++;
        afd.moviSize += (chunkSize + paddingSize);
        afd.a.totalBytes += bytesInBuffer;

        if (afd.pipe) {
            afd.fileSize = afd.moviSize = 0;
            bytesInBuffer = 0;
            return;
        }

        bufIndex = 0;
        WRITE_STRING("01wb");
        WRITE_4BYTES(0);
        WRITE_4BYTES(chunkOffset);
        WRITE_4BYTES(bytesInBuffer);
        SafeFS_Write(buffer, 16, afd.idxF);

        afd.numIndices++;

        bytesInBuffer = 0;
    }
}

void CL_TakeVideoFrame(void) {
    if (!afd.fileOpen)
        return;

    /* into an encoder: asynchronous readback, frames may come a few frames later (CL_CloseAVIFile flushes them) */
    if ((afd.pipe || afd.encoder) && re.CaptureVideoFrame) {
        re.CaptureVideoFrame(afd.width, afd.height, afd.cBuffer, afd.eBuffer, afd.frameFormat);
        return;
    }
    re.TakeVideoFrame(afd.width, afd.height,
                      afd.cBuffer, afd.eBuffer, afd.motionJpeg);
}

/*
Motion blur for video capture. Quality is cl_aviMotionBlur, the sub-frames
drawn per video frame; intensity is cl_aviShutter, the part of the frame
interval they sample (degrees of a film shutter), and cl_aviShutterWindow,
how the sub-frames are weighted: 0 box (all equal, hard ghost copies at low
sub-frame counts), 1 smooth (raised cosine, the ends of a streak fade),
2 trail (rising ramp, a streak fades out behind the moving thing).
*/
static float CL_VideoSubFrameWeight(int subFrame) {
    float x = (subFrame + 0.5f) / afd.numSubFrames;

    switch (afd.window) {
        case 1: {
            float s = sinf(M_PI * x);
            return s * s;
        }
        case 2: return x;
        default: return 1.0f;
    }
}

/*
Called once per client frame while recording, before the clock moves: hands
the frame drawn last to the renderer and returns the part of the video frame
interval the clock advances before the next one is drawn. The sub-frames
sample the first shutter / 360 of the interval at even steps and the last
step closes it, so each video frame still stands for one interval and sound
(S_GetSoundtime) advances by the same parts. Without motion blur every frame
is a video frame and the step is 1.
*/
float CL_TakeVideoSubFrame(void) {
    int n, i;

    if (afd.subFrame == 0) {
        afd.numSubFrames = (int)Com_Clamp(0, 64, cl_aviMotionBlur->integer);
        afd.shutter = Com_Clamp(0.0f, 360.0f, cl_aviShutter->value) / 360.0f;
        afd.window = (int)Com_Clamp(0, 2, cl_aviShutterWindow->integer);
        if (afd.shutter <= 0.0f) {
            afd.numSubFrames = 0;
        }
        afd.weightSum = 0.0f;
        for (i = 0; i < afd.numSubFrames; i++) {
            afd.weightSum += CL_VideoSubFrameWeight(i);
        }
    }
    n = afd.numSubFrames;

    if (n < 2 || !re.AccumulateVideoFrame ||
        !re.AccumulateVideoFrame(afd.subFrame, n, CL_VideoSubFrameWeight(afd.subFrame) / afd.weightSum)) {
        if (n >= 2 && !afd.blurWarned) {
            Com_Printf(S_COLOR_YELLOW "cl_aviMotionBlur needs the OpenGL2 renderer with r_enableColorCorrect 1; "
                                      "recording without motion blur\n");
            afd.blurWarned = qtrue;
        }
        afd.subFrame = 0;
        afd.stepFrac = 1.0f;
        CL_TakeVideoFrame();
        return afd.stepFrac;
    }

    if (afd.subFrame == n - 1) {
        CL_TakeVideoFrame();
        afd.stepFrac = 1.0f - afd.shutter * (n - 1) / n;
        afd.subFrame = 0;
    } else {
        afd.stepFrac = afd.shutter / n;
        afd.subFrame++;
    }
    return afd.stepFrac;
}

/* The part of a video frame the sound advances this client frame. */
float CL_VideoStepFraction(void) {
    return afd.stepFrac > 0.0f ? afd.stepFrac : 1.0f;
}

static qboolean CL_CloseAVIFile(void);

static qboolean afdLastOk;

qboolean CL_CloseAVI(void) {
    afdLastOk = CL_CloseAVIFile();
    Cvar_Set("cl_videoPause", "0");
    return afdLastOk;
}

qboolean CL_VideoLastOk(void) {
    return afdLastOk;
}

static qboolean CL_CloseAVIFile(void) {
    int indexRemainder;
    int indexSize = afd.numIndices * 16;
    const char* idxFileName = va("%s" INDEX_FILE_EXTENSION, afd.fileName);

    if (!afd.fileOpen)
        return qfalse;

    /* the frames still being read back go out before the encoder is closed */
    if ((afd.pipe || afd.encoder) && re.FlushVideoFrames) {
        re.FlushVideoFrames();
    }

    afd.fileOpen = qfalse;
    com_uncappedFrames = qfalse;
    Cvar_Set("cl_videoRecording", "0");

    if (afd.encoder) {
        int code;

        Z_Free(afd.cBuffer);
        Z_Free(afd.eBuffer);
        code = Sys_VideoClose(afd.encoder);
        afd.encoder = NULL;
        if (code) {
            Com_Printf(S_COLOR_RED "The video encoder could not finish %s (code 0x%08x)\n", afd.fileName, code);
            return qfalse;
        }
        Com_Printf("Wrote %d:%d frames to %s\n", afd.numVideoFrames, afd.numAudioFrames, afd.fileName);
        return qtrue;
    }

    if (afd.pipe) {
        char log[MAX_OSPATH];
        int code;

        Z_Free(afd.cBuffer);
        Z_Free(afd.eBuffer);
        code = Sys_PipeClose(afd.pipe);
        afd.pipe = NULL;
        Com_sprintf(log, sizeof(log), "%s", FS_BuildOSPath(cl_videoHome, FS_GetCurrentGameDir(),
                                                           va("%s.log", afd.fileName)));
        if (code) {
            Com_Printf(S_COLOR_RED "ffmpeg could not finish %s (code %d), see %s\n", afd.fileName, code, log);
            return qfalse;
        }
        remove(log);
        Com_Printf("Wrote %d:%d frames to %s\n", afd.numVideoFrames, afd.numAudioFrames, afd.fileName);
        return qtrue;
    }

    FS_Seek(afd.idxF, 4, FS_SEEK_SET);
    bufIndex = 0;
    WRITE_4BYTES(indexSize);
    SafeFS_Write(buffer, bufIndex, afd.idxF);
    FS_FCloseFile(afd.idxF);

    if ((indexSize = FS_FOpenFileRead(idxFileName,
                                      &afd.idxF, qtrue)) <= 0) {
        FS_FCloseFile(afd.f);
        return qfalse;
    }

    indexRemainder = indexSize;

    while (indexRemainder > MAX_AVI_BUFFER) {
        FS_Read(buffer, MAX_AVI_BUFFER, afd.idxF);
        SafeFS_Write(buffer, MAX_AVI_BUFFER, afd.f);
        afd.fileSize += MAX_AVI_BUFFER;
        indexRemainder -= MAX_AVI_BUFFER;
    }
    FS_Read(buffer, indexRemainder, afd.idxF);
    SafeFS_Write(buffer, indexRemainder, afd.f);
    afd.fileSize += indexRemainder;
    FS_FCloseFile(afd.idxF);

    FS_HomeRemove(idxFileName);

    FS_Seek(afd.f, 0, FS_SEEK_SET);
    CL_WriteAVIHeader();

    bufIndex = 4;
    WRITE_4BYTES(afd.fileSize - 8);

    bufIndex = afd.moviOffset + 4;
    WRITE_4BYTES(afd.moviSize);

    SafeFS_Write(buffer, bufIndex, afd.f);

    Z_Free(afd.cBuffer);
    Z_Free(afd.eBuffer);
    FS_FCloseFile(afd.f);

    Com_Printf("Wrote %d:%d frames to %s\n", afd.numVideoFrames, afd.numAudioFrames, afd.fileName);

    return qtrue;
}

qboolean CL_VideoRecording(void) {
    return afd.fileOpen;
}

/* Keep the encoder open while a director seeks between demo shots. */
qboolean CL_VideoCapturing(void) {
    return CL_VideoRecording() && !Cvar_VariableIntegerValue("cl_videoPause");
}

static void CL_VideoFileName(char* out, int size, const char* arg, const char* ext) {
    char name[64];
    int i = 0, n = 0;

    while (arg[i] && n < (int)sizeof(name) - 1) {
        char c = arg[i++];

        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            name[n++] = c;
        }
    }
    name[n] = '\0';
    if (!n) {
        qtime_t t;

        Com_RealTime(&t);
        Com_sprintf(name, sizeof(name), "%04d-%02d-%02d_%02d-%02d-%02d", 1900 + t.tm_year, 1 + t.tm_mon, t.tm_mday,
                    t.tm_hour, t.tm_min, t.tm_sec);
    }
    Com_sprintf(out, size, "videos/%s.%s", name, ext);
    for (i = 2; i < 1000 && FS_FileExists(out); i++) {
        Com_sprintf(out, size, "videos/%s_%i.%s", name, i, ext);
    }
}

static qboolean CL_VideoExeAt(char* exe, int size, const char* dir, int dirLen) {
    FILE* f;

#ifdef _WIN32
    Com_sprintf(exe, size, "%.*s%cffmpeg.exe", dirLen, dir, PATH_SEP);
#else
    Com_sprintf(exe, size, "%.*s%cffmpeg", dirLen, dir, PATH_SEP);
#endif
    f = Sys_FOpen(exe, "rb");
    if (!f) {
        return qfalse;
    }
    fclose(f);
    return qtrue;
}

static qboolean CL_VideoFindExe(char* exe, int size) {
    const char* binary = Sys_BinaryPath();
    const char* path = getenv("PATH");
#ifdef _WIN32
    const char sep = ';';
#else
    const char sep = ':';
#endif

    if (CL_VideoExeAt(exe, size, binary, (int)strlen(binary))) {
        return qtrue;
    }
    while (path && *path) {
        const char* end = strchr(path, sep);
        int len = end ? (int)(end - path) : (int)strlen(path);

        if (len && path[0] != '.' && CL_VideoExeAt(exe, size, path, len)) {
            return qtrue;
        }
        path = end ? end + 1 : NULL;
    }
    return qfalse;
}

#define MAX_PIPE_ARGS 64

/*
Split cl_aviPipeFormat into ffmpeg arguments: spaces separate them, double
quotes keep spaces inside one. Writes the strings into buf and returns how
many fit in args (0 when the cvar is empty or too long).
*/
static int CL_VideoPipeArgs(const char** args, int maxArgs, char* buf, int bufSize) {
    const char* s = cl_aviPipeFormat->string;
    int n = 0, len = 0;

    while (*s) {
        qboolean quoted = qfalse;

        while (*s == ' ' || *s == '\t') {
            s++;
        }
        if (!*s) {
            break;
        }
        if (n == maxArgs) {
            return 0;
        }
        args[n++] = buf + len;
        while (*s && (quoted || (*s != ' ' && *s != '\t'))) {
            if (*s == '"') {
                quoted = !quoted;
            } else {
                if (len >= bufSize - 1) {
                    return 0;
                }
                buf[len++] = *s;
            }
            s++;
        }
        if (len >= bufSize) {
            return 0;
        }
        buf[len++] = '\0';
    }
    return n;
}

/*
The options cl_aviPipeFormat may use, and whether each takes a value: codec
settings only. Anything else (inputs, maps, filters, attachments, a bare word
ffmpeg would take as one more output file) is refused, and no value may name
a path, so a command that sets the cvar can choose how the video is encoded
but cannot make ffmpeg read or write other files.
*/
static const struct {
    const char* name;
    qboolean value;
} cl_pipeOptions[] = {
    {"-c:v", qtrue},        {"-codec:v", qtrue},     {"-vcodec", qtrue},       {"-preset", qtrue},
    {"-tune", qtrue},       {"-profile:v", qtrue},   {"-level", qtrue},        {"-rc", qtrue},
    {"-cq", qtrue},         {"-qp", qtrue},          {"-crf", qtrue},          {"-b:v", qtrue},
    {"-maxrate", qtrue},    {"-maxrate:v", qtrue},   {"-bufsize", qtrue},      {"-bufsize:v", qtrue},
    {"-g", qtrue},          {"-bf", qtrue},          {"-b_ref_mode", qtrue},   {"-rc-lookahead", qtrue},
    {"-spatial-aq", qtrue}, {"-temporal-aq", qtrue}, {"-aq-strength", qtrue},  {"-multipass", qtrue},
    {"-gpu", qtrue},        {"-threads", qtrue},     {"-x264-params", qtrue},  {"-x265-params", qtrue},
    {"-frames:v", qtrue},   {"-vframes", qtrue},     {"-movflags", qtrue},     {"-c:a", qtrue},
    {"-b:a", qtrue},        {"-an", qfalse},
};

static qboolean CL_VideoPipeArgsAllowed(const char** args, int n) {
    int i, j;

    for (i = 0; i < n; i++) {
        for (j = 0; j < (int)ARRAY_LEN(cl_pipeOptions); j++) {
            if (!strcmp(args[i], cl_pipeOptions[j].name)) {
                break;
            }
        }
        if (j == (int)ARRAY_LEN(cl_pipeOptions)) {
            Com_Printf(S_COLOR_YELLOW "cl_aviPipeFormat: \"%s\" is not an allowed codec option\n", args[i]);
            return qfalse;
        }
        if (cl_pipeOptions[j].value) {
            const char* v = ++i < n ? args[i] : "";

            if (!v[0] || (v[0] == '-' && !(v[1] >= '0' && v[1] <= '9')) || strchr(v, '/') || strchr(v, '\\')) {
                Com_Printf(S_COLOR_YELLOW "cl_aviPipeFormat: bad value for %s\n", cl_pipeOptions[j].name);
                return qfalse;
            }
        }
    }
    return qtrue;
}

/* qfalse, with the reason in the console, when cl_aviPipeFormat is set but cannot be used */
static qboolean CL_VideoPipeFormatOk(const char** args, char* buf, int bufSize, int* count) {
    *count = 0;
    if (!cl_aviPipeFormat->string[0]) {
        return qtrue;
    }
    *count = CL_VideoPipeArgs(args, MAX_PIPE_ARGS, buf, bufSize);
    if (!*count) {
        Com_Printf(S_COLOR_YELLOW "cl_aviPipeFormat is empty or has more than %i options\n", MAX_PIPE_ARGS);
        return qfalse;
    }
    return CL_VideoPipeArgsAllowed(args, *count);
}

/* the frame layout `video` pipes into ffmpeg */
static int CL_VideoPipeLayout(void) {
    if (cl_aviPipeYUV->integer && re.CaptureVideoFrame && !(cls.glconfig.vidWidth & 1) && !(cls.glconfig.vidHeight & 1)) {
        return VIDEOFRAME_I420;
    }
    return VIDEOFRAME_BGR;
}

static void* CL_VideoOpenFfmpeg(const char* file, int frameFormat) {
    char out[MAX_OSPATH];
    char log[MAX_OSPATH];
    char exe[MAX_OSPATH];
    char crf[16];
    const char* argv[] = {exe,           "-hide_banner",
                          "-loglevel",   "warning",
                          "-f",          "avi",
                          "-i",          "-",
                          "-vf",         frameFormat == VIDEOFRAME_I420 ?
                                             /* already converted: only tag the frames as the scale filter
                                                does (range and matrix), so nothing converts them again */
                                             "setparams=range=tv:colorspace=bt709" :
                                             "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p",
                          "-c:v",        "libx264",
                          "-preset",     "medium",
                          "-crf",        crf,
                          "-colorspace", "bt709",
                          "-color_primaries", "bt709",
                          "-color_trc",  "bt709",
                          "-c:a",        "aac",
                          "-b:a",        "320k",
                          "-movflags",   "+faststart",
                          "-y",          out,
                          NULL};
    const char* custom[MAX_PIPE_ARGS + 20];
    char customBuf[MAX_CVAR_VALUE_STRING];
    int n;

    if (!CL_VideoFindExe(exe, sizeof(exe))) {
        return NULL;
    }
    Q_strncpyz(out, FS_BuildOSPath(cl_videoHome, FS_GetCurrentGameDir(), file), sizeof(out));
    Com_sprintf(log, sizeof(log), "%s.log", out);
    Com_sprintf(crf, sizeof(crf), "%i", (int)Com_Clamp(0, 51, cl_videoCrf->value));
    FS_CreatePath(out);
    if (!CL_VideoPipeFormatOk(custom + 10, customBuf, sizeof(customBuf), &n)) {
        return NULL;
    }
    if (!n) {
        return Sys_PipeOpen(argv, log);
    }
    /* the same input, colour conversion, colour tags and output; the codec options from cl_aviPipeFormat */
    Com_Memcpy(custom, argv, 10 * sizeof(*custom));
    Com_Memcpy(custom + 10 + n, argv + 16, 6 * sizeof(*custom));
    custom[16 + n] = "-y";
    custom[17 + n] = out;
    custom[18 + n] = NULL;
    return Sys_PipeOpen(custom, log);
}

static qboolean CL_VideoOpenEncoder(const char* file) {
    char out[MAX_OSPATH];
    void* encoder;
    int rate;

    if (cl_videoFrameRate->integer <= 0) {
        return qfalse;
    }
    Com_Memset(&afd, 0, sizeof(aviFileData_t));
    afd.frameRate = cl_videoFrameRate->integer;
    afd.width = cls.glconfig.vidWidth;
    afd.height = cls.glconfig.vidHeight;
    CL_VideoAudioFormat();
    rate = afd.audio ? (afd.a.rate % 8000 ? 44100 : 48000) : 0;
    Q_strncpyz(out, FS_BuildOSPath(cl_videoHome, FS_GetCurrentGameDir(), file), sizeof(out));
    FS_CreatePath(out);
    encoder = Sys_VideoOpen(out, afd.width, afd.height, afd.frameRate, rate);
    if (!encoder) {
        return qfalse;
    }
    Q_strncpyz(afd.fileName, file, MAX_QPATH);
    afd.encoder = encoder;
    afd.encoderRate = rate;
    if (rate) {
        CL_VideoResampleStart();
    }
    afd.framePeriod = (int)(1000000.0f / afd.frameRate);
    afd.cBuffer = Z_Malloc((afd.width * 4 + MAX_PACK_LEN - 1) * afd.height + MAX_PACK_LEN - 1);
    afd.eBuffer = Z_Malloc(PAD(afd.width * 3, AVI_LINE_PADDING) * afd.height);
    afd.fileOpen = qtrue;
    com_uncappedFrames = qtrue;
    Cvar_Set("cl_videoRecording", "1");
    return qtrue;
}

void CL_VideoInit(void) {
    Q_strncpyz(cl_videoHome, Cvar_VariableString("fs_homepath"), sizeof(cl_videoHome));
}

void CL_Video_f(void) {
    char file[MAX_QPATH];
    void* pipe;
    int layout;

    if (!clc.demoplaying) {
        Com_Printf("video only works while playing a demo\n");
        return;
    }
    if (afd.fileOpen) {
        Com_Printf("Already recording %s\n", afd.fileName);
        return;
    }
    {
        const char* args[MAX_PIPE_ARGS];
        char buf[MAX_CVAR_VALUE_STRING];
        int n;

        if (!CL_VideoPipeFormatOk(args, buf, sizeof(buf), &n)) {
            Com_Printf(S_COLOR_RED "Could not start the video: fix or clear cl_aviPipeFormat\n");
            return;
        }
    }
    CL_VideoFileName(file, sizeof(file), Cmd_Argc() > 1 ? Cmd_Argv(1) : "", "mp4");
    if (CL_VideoOpenEncoder(file)) {
        Com_Printf("Recording %s at %i fps. stopvideo ends it, and so does the end of the demo.\n", file,
                   afd.frameRate);
        return;
    }
    layout = CL_VideoPipeLayout();
    pipe = CL_VideoOpenFfmpeg(file, layout);
    if (!pipe) {
        Com_Printf(S_COLOR_YELLOW "ffmpeg not found: recording a large .avi instead. Put ffmpeg next to the game for .mp4\n");
        CL_VideoFileName(file, sizeof(file), Cmd_Argc() > 1 ? Cmd_Argv(1) : "", "avi");
    }
    if (!CL_OpenAVIForWriting(file, pipe, layout)) {
        if (pipe) {
            Sys_PipeClose(pipe);
        }
        Com_Printf(S_COLOR_RED "Could not start the video\n");
        return;
    }
    Com_Printf("Recording %s at %i fps. stopvideo ends it, and so does the end of the demo.\n", file, afd.frameRate);
}

qboolean CL_VideoRecordTo(const char* file) {
    void* pipe;
    int layout;

    if (!clc.demoplaying || afd.fileOpen) {
        return qfalse;
    }
    afdLastOk = qfalse;
    if (CL_VideoOpenEncoder(file)) {
        return qtrue;
    }
    layout = CL_VideoPipeLayout();
    pipe = CL_VideoOpenFfmpeg(file, layout);
    if (!pipe) {
        return qfalse;
    }
    if (!CL_OpenAVIForWriting(file, pipe, layout)) {
        Sys_PipeClose(pipe);
        return qfalse;
    }
    return qtrue;
}

void CL_StopVideo_f(void) {
    if (afd.fileOpen) {
        CL_CloseAVI();
    }
}
