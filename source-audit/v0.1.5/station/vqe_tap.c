/* Copy the already processed vqe_0 output from the stock engine. The original
 * function, its buffers and its return value are preserved. This ABI was
 * checked against the pinned Lite 2 library in bridge.py; no code addresses or
 * firmware patching are used. Never block the assistant on a slow receiver.
 */
#include "vqe_metrics.h"
typedef __SIZE_TYPE__ size_t;
struct m4_timespec { long tv_sec, tv_nsec; };
extern int clock_gettime(int, struct m4_timespec *);
extern int getpid(void);
extern void *dlsym(void *, const char *);
extern char *getenv(const char *);
extern int socket(int, int, int);
extern long sendto(int, const void *, size_t, int, const void *, unsigned int);
extern long write(int, const void *, size_t);
extern int *__errno_location(void);
extern void _exit(int);
extern double strtod(const char *, char **);

struct unix_address { unsigned short family; char path[108]; };
static void *(*next_output)(void *, unsigned int, unsigned int, const float **, size_t *);
static struct unix_address address;
static unsigned int address_length;
static int tap_socket = -1, initialized;
static struct unix_address diag_address;
static unsigned int diag_length;
static struct m4_timespec diag_started;
static unsigned char diag_lock;
static struct m4_vqe_metrics window;
static struct m4_timespec previous;
static void *previous_engine;
static int have_previous;
static m4_u32 diag_sequence;

static void diag_init(void) {
    const char *path = getenv("ALICE_VQE_METRICS_SOCKET");
    unsigned int n = 0;
    if (!path || !path[0]) return;
    while (path[n] && n < sizeof(diag_address.path)-1) {
        diag_address.path[n] = path[n]; ++n;
    }
    if (path[n]) return;
    /* Do not send diagnostic frames into the PCM socket. */
    unsigned int i = 0;
    while (path[i] && path[i] == address.path[i]) ++i;
    if (!path[i] && !address.path[i]) return;
    if (clock_gettime(1, &diag_started) != 0) return;
    diag_address.family = 1;
    diag_length = (unsigned int)sizeof(diag_address.family)+n+1;
}

/* One bounded diagnostic window per initialization; no automatic rearm. */
static int diag_active(struct m4_timespec *now) {
    if (!diag_length || clock_gettime(1, now) != 0) return 0;
    if (now->tv_sec < diag_started.tv_sec) return 0;
    unsigned long elapsed = (unsigned long)now->tv_sec -
                            (unsigned long)diag_started.tv_sec;
    return elapsed < 180UL ||
           (elapsed == 180UL && now->tv_nsec < diag_started.tv_nsec);
}

static void diag_merge(const struct m4_vqe_metrics *d, void *engine,
                       const struct m4_timespec *now) {
    struct m4_timespec current;
    if (!diag_active(&current) || __atomic_test_and_set(&diag_lock, __ATOMIC_ACQUIRE)) return;
    if (!window.calls) {
        window.revision = 1;
        window.pid = (m4_u32)getpid();
        window.start_sec = (m4_u32)now->tv_sec;
        window.start_nsec = (m4_u32)now->tv_nsec;
    }
    if (have_previous) {
        long seconds = now->tv_sec - previous.tv_sec;
        long ns = now->tv_nsec - previous.tv_nsec;
        if (seconds > 4 || seconds < 0) ++window.gap_overflow;
        else {
            long us = seconds * 1000000L + ns / 1000L;
            if (us >= 0 && (m4_u32)us > window.max_gap_us) window.max_gap_us = (m4_u32)us;
        }
        if (engine != previous_engine) ++window.engine_changes;
    }
    previous = *now; previous_engine = engine; have_previous = 1;
#define ADD(k) window.k += d->k
    ADD(calls); ADD(errors); ADD(invalid_blocks); ADD(samples); ADD(finite_samples);
    ADD(nonfinite_samples); ADD(datagrams); ADD(sent_samples); ADD(failed_samples);
    ADD(send_errors); ADD(eagain); ADD(enoent); ADD(other_errors); ADD(clipped);
    ADD(full_packets); ADD(partial_packets); ADD(float_power); ADD(pcm_power);
#undef ADD
    if (d->float_peak > window.float_peak) window.float_peak = d->float_peak;
    if (d->pcm_peak > window.pcm_peak) window.pcm_peak = d->pcm_peak;
    if (d->min_frames && (!window.min_frames || d->min_frames < window.min_frames))
        window.min_frames = d->min_frames;
    if (d->max_frames > window.max_frames) window.max_frames = d->max_frames;
    long ds = now->tv_sec - (long)window.start_sec;
    long dn = now->tv_nsec - (long)window.start_nsec;
    if (ds > 1 || (ds >= 0 && ds * 1000000000L + dn >= 100000000L)) {
        window.sequence = ++diag_sequence;
        window.end_sec = (m4_u32)now->tv_sec;
        window.end_nsec = (m4_u32)now->tv_nsec;
        /* Separate best-effort diagnostic datagram; never retry or block. */
        if (diag_active(&current))
            (void)sendto(tap_socket, &window, sizeof(window), 0x40 | 0x4000,
                         &diag_address, diag_length);
        /* Avoid compiler-emitted memset dependency under -nostdlib. */
        volatile unsigned char *p = (volatile unsigned char *)&window;
        for (size_t j=0; j<sizeof(window); ++j) p[j]=0;
    }
    __atomic_clear(&diag_lock, __ATOMIC_RELEASE);
}


static void initialize(void) {
    initialized = 1;
    const char *path = getenv("ALICE_CAPTURE_SOCKET");
    if (!path || !path[0]) return; /* Opt in only through the bridge profile. */
    unsigned int n = 0;
    while (path[n] && n < sizeof(address.path) - 1) {
        address.path[n] = path[n];
        ++n;
    }
    if (path[n]) return;
    address.path[n] = 0;
    address.family = 1;
    address_length = (unsigned int)sizeof(address.family) + n + 1;
    tap_socket = socket(1, 2 | 04000 | 02000000, 0);
    if (tap_socket >= 0) {
        diag_init();
        const char text[] = "ALICE_VQE_TAP channel=vqe_0 type=6 index=0 rate=16000 format=s16le\n";
        /* One short startup diagnostic. PCM and recognized words are not logged. */
        write(2, text, sizeof(text) - 1);
    }
}

/* Optional per-model level correction read once from ALICE_CAPTURE_GAIN.
 * Yandex Station 2 keeps whisper-level floats in the vqe buffer (~-51 dBFS
 * speech) and needs ~16x; Lite 1/2 keep the default 1.0f. */
static float capture_gain(void) {
    static float gain;
    if (gain == 0.0f) {
        const char *text = getenv("ALICE_CAPTURE_GAIN");
        char *end = 0;
        double value = text && *text ? strtod(text, &end) : 0.0;
        /* Reject NaN, infinity, trailing garbage and excessive amplification. */
        gain = end && end != text && !*end && value >= 0.015625 && value <= 64.0 ?
               (float)value : 1.0f;
    }
    return gain;
}

void *YandexVqeC_GetOutputChannelData(void *engine, unsigned int kind,
                                    unsigned int index, const float **data,
                                    size_t *frames) {
    int entered_errno = *__errno_location();
    if (!next_output) next_output = dlsym((void *)(long)-1, "YandexVqeC_GetOutputChannelData");
    *__errno_location() = entered_errno;
    if (!next_output) _exit(2); /* The pinned original symbol must exist. */
    void *error = next_output(engine, kind, index, data, frames);
    int original_errno = *__errno_location();
    /* AudioInputChannelType VQE=6, channel 0 is named vqe_0 by the stock
     * device. Raw microphones, feedback, BNR and other zones are not exported.
     * Its normalized float32 samples are converted like the stock consumer
     * (scale 32768), with explicit saturation and NaN handling.
     */
    struct m4_vqe_metrics d;
    struct m4_timespec now;
    int measure = 0;
    if (!error && kind == 6 && index == 0 && data && frames && *data &&
        *frames > 0 && *frames <= 4096) {
        if (!initialized) initialize();
        if (tap_socket >= 0) {
            measure = diag_active(&now);
            if (measure) {
                volatile unsigned char *p = (volatile unsigned char *)&d;
                for (size_t j=0; j<sizeof(d); ++j) p[j]=0;
                d.calls=1; d.samples=(m4_u32)*frames;
                d.min_frames=d.max_frames=(m4_u32)*frames;
            }
            const float scale = 32768.0f * capture_gain();
            short packet[160]; /* At most 10 ms of mono 16 kHz per datagram. */
            for (size_t offset = 0; offset < *frames;) {
                size_t count = *frames - offset;
                if (count > 160) count = 160;
                for (size_t i = 0; i < count; ++i) {
                    float value = (*data)[offset + i];
                    float scaled = value * scale;
                    packet[i] = scaled != scaled ? 0 : scaled >= 32767.0f ? 32767 :
                                scaled <= -32768.0f ? -32768 : (short)scaled;
                    if (measure) {
                        if (__builtin_isfinite(value)) {
                            double f = value, a = f < 0 ? -f : f;
                            d.float_power += f*f; ++d.finite_samples;
                            if (a > d.float_peak) d.float_peak=a;
                        } else ++d.nonfinite_samples;
                        double q = (double)packet[i] * (1.0/32768.0);
                        double a = q < 0 ? -q : q;
                        d.pcm_power += q*q;
                        if (a > d.pcm_peak) d.pcm_peak=a;
                        if (scaled > 32767.0f || scaled < -32768.0f) ++d.clipped;
                    }
                }
                long sent = sendto(tap_socket, packet, count * sizeof(short), 0x40 | 0x4000,
                                   &address, address_length);
                if (measure) {
                    ++d.datagrams;
                    if (count == 160) ++d.full_packets; else ++d.partial_packets;
                    if (sent == (long)(count*sizeof(short))) d.sent_samples+=(m4_u32)count;
                    else {
                        ++d.send_errors; d.failed_samples+=(m4_u32)count;
                        int e = sent < 0 ? *__errno_location() : 0;
                        if (e == 11) ++d.eagain;
                        else if (e == 2) ++d.enoent;
                        else ++d.other_errors;
                    }
                }
                offset += count;
            }
        }
    }
    if (!measure && diag_length && kind==6 && index==0 &&
        (error || !data || !frames || !*data || !*frames || *frames>4096) &&
        diag_active(&now)) {
        volatile unsigned char *p=(volatile unsigned char *)&d;
        for(size_t j=0;j<sizeof(d);++j)p[j]=0;
        d.calls=1; d.errors=error!=0; d.invalid_blocks=error==0;
        measure=1;
    }
    if (measure) diag_merge(&d,engine,&now);
    *__errno_location() = original_errno;
    return error;
}
