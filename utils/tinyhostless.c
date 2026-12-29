/* tinyhostless.c
**
** Copyright 2011, The Android Open Source Project
**
** Redistribution and use in source and binary forms, with or without
** modification, are permitted provided that the following conditions are met:
**     * Redistributions of source code must retain the above copyright
**       notice, this list of conditions and the following disclaimer.
**     * Redistributions in binary form must reproduce the above copyright
**       notice, this list of conditions and the following disclaimer in the
**       documentation and/or other materials provided with the distribution.
**     * Neither the name of The Android Open Source Project nor the names of
**       its contributors may be used to endorse or promote products derived
**       from this software without specific prior written permission.
**
** THIS SOFTWARE IS PROVIDED BY The Android Open Source Project ``AS IS'' AND
** ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
** IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
** ARE DISCLAIMED. IN NO EVENT SHALL The Android Open Source Project BE LIABLE
** FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
** DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
** SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
** CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
** LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
** OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
** DAMAGE.
*/

/* Playback data to a PCM device recorded from a capture PCM device. */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <tinyalsa/pcm.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

/* Used when that particular device isn't opened. */
#define TINYHOSTLESS_DEVICE_UNDEFINED 255

static volatile sig_atomic_t close_h;

static int play_sample(unsigned int card, unsigned int p_device,
                       unsigned int c_device, const struct pcm_config *config,
                       unsigned int play_cap_time, int do_loopback);

static void usage(const char *name)
{
    fprintf(stderr, "Usage: %s [-D card] [-P playback device]"
            " [-C capture device] [-p period_size] [-n n_periods]"
            " [-c num_channels] [-b number_bits] [-r sample_rate] [-l]"
            " [-T playback/capture time]\n\n"
            "Used to enable 'hostless' mode for audio devices with a DSP back-end.\n"
            "Alternatively, specify '-l' for loopback mode: this program will read\n"
            "from the capture device and write to the playback device.\n", name);
}

static int parse_uint(const char *arg, unsigned int *value)
{
    char *end;
    unsigned long parsed;

    if (arg[0] < '0' || arg[0] > '9')
        return 0;
    errno = 0;
    parsed = strtoul(arg, &end, 10);
    if (errno || *end || parsed > UINT_MAX)
        return 0;
    *value = (unsigned int)parsed;
    return 1;
}

int main(int argc, char **argv)
{
    unsigned int card = 0;
    unsigned int p_device = TINYHOSTLESS_DEVICE_UNDEFINED;
    unsigned int c_device = TINYHOSTLESS_DEVICE_UNDEFINED;
    unsigned int number_bits = 16;
    unsigned int play_cap_time = 0;
    int do_loopback = 0;
    int opt;
    uint64_t frame_bytes;
    uint64_t buffer_frames;
    struct pcm_config config = {
        .channels = 2,
        .rate = 48000,
        .period_size = 192,
        .period_count = 4,
        .format = PCM_FORMAT_S16_LE,
    };

    if (argc < 2) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    opterr = 0;
    while ((opt = getopt(argc, argv, "D:P:C:p:n:c:b:r:lT:")) != -1) {
        unsigned int *value;

        switch (opt) {
        case 'D': value = &card; break;
        case 'P': value = &p_device; break;
        case 'C': value = &c_device; break;
        case 'p': value = &config.period_size; break;
        case 'n': value = &config.period_count; break;
        case 'c': value = &config.channels; break;
        case 'b': value = &number_bits; break;
        case 'r': value = &config.rate; break;
        case 'T': value = &play_cap_time; break;
        case 'l': do_loopback = 1; continue;
        default:
            usage(argv[0]);
            return EINVAL;
        }
        if (!parse_uint(optarg, value) ||
            ((opt == 'P' || opt == 'C') &&
             *value >= TINYHOSTLESS_DEVICE_UNDEFINED)) {
            fprintf(stderr, "Invalid value for -%c: %s\n", opt, optarg);
            return EINVAL;
        }
    }
    if (optind != argc) {
        usage(argv[0]);
        return EINVAL;
    }

    if (p_device == TINYHOSTLESS_DEVICE_UNDEFINED &&
        c_device == TINYHOSTLESS_DEVICE_UNDEFINED) {
        fprintf(stderr, "Specify at least one of -C (capture device) or -P (playback device).\n");
        return EINVAL;
    }
    if (do_loopback && (p_device == TINYHOSTLESS_DEVICE_UNDEFINED ||
                        c_device == TINYHOSTLESS_DEVICE_UNDEFINED)) {
        fprintf(stderr, "Loopback requires both playback and capture devices.\n");
        return EINVAL;
    }
    if (!config.channels || !config.rate || !config.period_size ||
        !config.period_count) {
        fprintf(stderr, "Channels, sample rate, period size and period count must be nonzero.\n");
        return EINVAL;
    }
    switch (number_bits) {
    case 16: config.format = PCM_FORMAT_S16_LE; break;
    case 24: config.format = PCM_FORMAT_S24_3LE; break;
    case 32: config.format = PCM_FORMAT_S32_LE; break;
    default:
        fprintf(stderr, "%u bits is not supported; use 16, 24 or 32.\n", number_bits);
        return EINVAL;
    }

    frame_bytes = (uint64_t)config.channels * (number_bits / 8);
    buffer_frames = (uint64_t)config.period_size * config.period_count;
    /* Keep frame counts, byte conversions and the default capture stop
     * threshold (ten buffers) within the modern PCM API's integer limits. */
    if (buffer_frames > INT_MAX || buffer_frames > UINT_MAX / 10 ||
        frame_bytes > UINT_MAX || buffer_frames > UINT_MAX / frame_bytes) {
        fprintf(stderr, "PCM buffer configuration is too large.\n");
        return EINVAL;
    }

    return play_sample(card, p_device, c_device, &config, play_cap_time,
                       do_loopback);
}

static int check_param(struct pcm_params *params, enum pcm_param param,
                       unsigned int value, const char *name, const char *unit)
{
    unsigned int min = pcm_params_get_min(params, param);
    unsigned int max = pcm_params_get_max(params, param);

    if (value < min) {
        fprintf(stderr, "%s is %u%s, device only supports >= %u%s\n",
                name, value, unit, min, unit);
        return 0;
    }
    if (value > max) {
        fprintf(stderr, "%s is %u%s, device only supports <= %u%s\n",
                name, value, unit, max, unit);
        return 0;
    }
    return 1;
}

static int check_params(unsigned int card, unsigned int device,
                        unsigned int direction, const struct pcm_config *config)
{
    struct pcm_params *params;
    int valid;

    params = pcm_params_get(card, device, direction | PCM_NONBLOCK);
    if (!params) {
        fprintf(stderr, "Unable to open PCM %s device %u.\n",
                direction == PCM_OUT ? "playback" : "capture", device);
        return 0;
    }

    valid = pcm_params_format_test(params, config->format);
    if (!valid)
        fprintf(stderr, "Requested PCM sample format is not supported.\n");
    valid &= check_param(params, PCM_PARAM_RATE, config->rate, "Sample rate", "Hz");
    valid &= check_param(params, PCM_PARAM_CHANNELS, config->channels, "Sample", " channels");
    valid &= check_param(params, PCM_PARAM_SAMPLE_BITS, pcm_format_to_bits(config->format),
                         "Bitwidth", " bits");
    valid &= check_param(params, PCM_PARAM_PERIOD_SIZE, config->period_size,
                         "Period size", " frames");
    valid &= check_param(params, PCM_PARAM_PERIODS, config->period_count,
                         "Period count", " periods");
    pcm_params_free(params);
    return valid;
}

static void stream_close(int sig)
{
    (void)sig;
    close_h = 1;
}

/* The termination signals stay blocked outside pselect, so a signal cannot
 * arrive between checking close_h and entering a blocking wait. */
static int wait_for_stream(struct pcm *pcm, int capture,
                           const struct timespec *end, const sigset_t *wait_mask)
{
    int fd = -1;

    if (pcm) {
        fd = pcm_get_poll_fd(pcm);
        if (fd < 0 || fd >= FD_SETSIZE) {
            errno = EINVAL;
            return -1;
        }
    }
    while (!close_h) {
        struct timespec timeout;
        struct timespec now;
        sigset_t pending;
        fd_set readfds;
        fd_set writefds;
        int ret;

        /* A ready descriptor may win over signal delivery in pselect. Check
         * pending termination signals too, so continuous audio cannot starve
         * shutdown while the signals are blocked outside the wait. */
        if (sigpending(&pending) < 0)
            return -1;
        if (sigismember(&pending, SIGINT) || sigismember(&pending, SIGHUP) ||
            sigismember(&pending, SIGTERM))
            return 0;
        if (end) {
            if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
                return -1;
            if (now.tv_sec > end->tv_sec ||
                (now.tv_sec == end->tv_sec && now.tv_nsec >= end->tv_nsec))
                return 0;
            timeout.tv_sec = end->tv_sec - now.tv_sec;
            timeout.tv_nsec = end->tv_nsec - now.tv_nsec;
            if (timeout.tv_nsec < 0) {
                timeout.tv_sec--;
                timeout.tv_nsec += 1000000000L;
            }
        }
        FD_ZERO(&readfds);
        FD_ZERO(&writefds);
        if (fd >= 0) {
            if (capture)
                FD_SET(fd, &readfds);
            else
                FD_SET(fd, &writefds);
        }
        ret = pselect(fd + 1, fd >= 0 && capture ? &readfds : NULL,
                      fd >= 0 && !capture ? &writefds : NULL, NULL,
                      end ? &timeout : NULL, wait_mask);
        if (ret < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (!ret || close_h)
            return 0;
        return 1;
    }
    return 0;
}

static int loopback(struct pcm *pcm_play, struct pcm *pcm_cap, char *buffer,
                    unsigned int frames, const struct timespec *end,
                    const sigset_t *wait_mask)
{
    for (;;) {
        unsigned int offset = 0;
        unsigned int captured;
        int ret = wait_for_stream(pcm_cap, 1, end, wait_mask);

        if (ret <= 0) {
            if (ret < 0)
                perror("Unable to wait for PCM capture");
            return ret < 0 ? EXIT_FAILURE : 0;
        }
        errno = 0;
        ret = pcm_readi(pcm_cap, buffer, frames);
        if (ret == -1 && (errno == EAGAIN || errno == EINTR))
            continue;
        if (ret <= 0 || (unsigned int)ret > frames) {
            fprintf(stderr, "Unable to read PCM capture (%s, returned %d frames)\n",
                    pcm_get_error(pcm_cap), ret);
            return EXIT_FAILURE;
        }
        captured = (unsigned int)ret;
        while (offset < captured) {
            ret = wait_for_stream(pcm_play, 0, end, wait_mask);
            if (ret <= 0) {
                if (ret < 0)
                    perror("Unable to wait for PCM playback");
                return ret < 0 ? EXIT_FAILURE : 0;
            }
            errno = 0;
            ret = pcm_writei(pcm_play,
                             buffer + pcm_frames_to_bytes(pcm_play, offset),
                             captured - offset);
            if (ret == -1 && (errno == EAGAIN || errno == EINTR))
                continue;
            if (ret <= 0 || (unsigned int)ret > captured - offset) {
                fprintf(stderr, "Unable to write PCM playback (%s, returned %d frames)\n",
                        pcm_get_error(pcm_play), ret);
                return EXIT_FAILURE;
            }
            offset += (unsigned int)ret;
        }
    }
}

static int play_sample(unsigned int card, unsigned int p_device,
                       unsigned int c_device, const struct pcm_config *config,
                       unsigned int play_cap_time, int do_loopback)
{
    const int signals[] = { SIGINT, SIGHUP, SIGTERM };
    struct sigaction action;
    struct sigaction old_actions[sizeof(signals) / sizeof(signals[0])];
    unsigned int handlers = 0;
    sigset_t block_mask;
    sigset_t old_mask;
    sigset_t wait_mask;
    struct pcm *pcm_play = NULL;
    struct pcm *pcm_cap = NULL;
    char *buffer = NULL;
    unsigned int frames = 0;
    unsigned int flags = PCM_NONBLOCK | PCM_NORESTART;
    struct timespec end;
    const struct timespec *deadline = NULL;
    int rc = EXIT_FAILURE;

    close_h = 0;
    sigemptyset(&block_mask);
    for (unsigned int i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
        sigaddset(&block_mask, signals[i]);
    if (sigprocmask(SIG_BLOCK, &block_mask, &old_mask) < 0) {
        perror("Unable to block termination signals");
        return EXIT_FAILURE;
    }
    wait_mask = old_mask;
    memset(&action, 0, sizeof(action));
    action.sa_handler = stream_close;
    sigemptyset(&action.sa_mask);
    for (unsigned int i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) {
        if (sigaction(signals[i], &action, &old_actions[i]) < 0) {
            perror("Unable to install termination signal handler");
            goto cleanup;
        }
        handlers++;
        sigdelset(&wait_mask, signals[i]);
    }

    if (p_device != TINYHOSTLESS_DEVICE_UNDEFINED) {
        if (!check_params(card, p_device, PCM_OUT, config))
            goto cleanup;
        pcm_play = pcm_open(card, p_device, PCM_OUT | flags, config);
        if (!pcm_play || !pcm_is_ready(pcm_play)) {
            fprintf(stderr, "Unable to open PCM playback device %u (%s)\n", p_device,
                    pcm_play ? pcm_get_error(pcm_play) : "out of memory");
            goto cleanup;
        }
    }
    if (c_device != TINYHOSTLESS_DEVICE_UNDEFINED) {
        if (!check_params(card, c_device, PCM_IN, config))
            goto cleanup;
        pcm_cap = pcm_open(card, c_device, PCM_IN | flags, config);
        if (!pcm_cap || !pcm_is_ready(pcm_cap)) {
            fprintf(stderr, "Unable to open PCM capture device %u (%s)\n", c_device,
                    pcm_cap ? pcm_get_error(pcm_cap) : "out of memory");
            goto cleanup;
        }
    }

    if (do_loopback) {
        unsigned int frame_bytes = pcm_frames_to_bytes(pcm_cap, 1);
        unsigned int size;

        frames = pcm_get_buffer_size(pcm_cap);
        if (!frames || frames > INT_MAX || !frame_bytes ||
            frames > UINT_MAX / frame_bytes ||
            frame_bytes != pcm_frames_to_bytes(pcm_play, 1)) {
            fprintf(stderr, "Invalid PCM buffer size or frame format.\n");
            goto cleanup;
        }
        size = pcm_frames_to_bytes(pcm_cap, frames);
        buffer = malloc(size);
        if (!buffer) {
            fprintf(stderr, "Unable to allocate %u bytes\n", size);
            rc = ENOMEM;
            goto cleanup;
        }
    }

    printf("%s: Playing device %u, Capture Device %u\n",
           do_loopback ? "Loopback" : "Hostless", p_device, c_device);
    printf("Sample: %u ch, %u hz, %u bit\n", config->channels, config->rate,
           pcm_format_to_bits(config->format));
    if (play_cap_time)
        printf("Duration in sec: %u\n", play_cap_time);
    else
        printf("Duration in sec: forever\n");

    /* Loopback playback starts automatically after writei has queued audio;
     * starting an empty playback stream would underrun before the first read. */
    if (pcm_play && (do_loopback ? pcm_prepare(pcm_play) : pcm_start(pcm_play)) < 0) {
        fprintf(stderr, "Unable to %s PCM playback device %u (%s)\n",
                do_loopback ? "prepare" : "start", p_device, pcm_get_error(pcm_play));
        goto cleanup;
    }
    if (pcm_cap && pcm_start(pcm_cap) < 0) {
        fprintf(stderr, "Unable to start PCM capture device %u (%s)\n",
                c_device, pcm_get_error(pcm_cap));
        goto cleanup;
    }
    if (play_cap_time) {
        if (clock_gettime(CLOCK_MONOTONIC, &end) < 0) {
            perror("Unable to read monotonic clock");
            goto cleanup;
        }
        end.tv_sec += play_cap_time;
        deadline = &end;
    }

    if (do_loopback) {
        rc = loopback(pcm_play, pcm_cap, buffer, frames, deadline, &wait_mask);
    } else {
        rc = wait_for_stream(NULL, 0, deadline, &wait_mask);
        if (rc < 0) {
            perror("Unable to wait for termination");
            rc = EXIT_FAILURE;
        }
    }

cleanup:
    free(buffer);
    if (pcm_cap)
        pcm_close(pcm_cap);
    if (pcm_play)
        pcm_close(pcm_play);
    /* Deliver any pending termination signal to our handler only after the
     * PCMs are closed, then restore the original dispositions. */
    if (sigprocmask(SIG_SETMASK, &old_mask, NULL) < 0) {
        perror("Unable to restore signal mask");
        rc = EXIT_FAILURE;
    }
    while (handlers) {
        handlers--;
        if (sigaction(signals[handlers], &old_actions[handlers], NULL) < 0) {
            perror("Unable to restore signal handler");
            rc = EXIT_FAILURE;
        }
    }
    return rc;
}
