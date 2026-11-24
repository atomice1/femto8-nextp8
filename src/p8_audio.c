/*
 * p8_audio.c
 *
 *  Created on: Dec 13, 2023
 *      Author: bbaker
 */

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>
#include "p8_audio.h"
#include "p8_dsp.h"
#include "p8_emu.h"
#include "queue.h"

#ifdef ENABLE_AUDIO
#ifndef OS_BAREMETAL
#include <pthread.h>
#endif

#ifdef SDL
#include "SDL.h"
#endif

#ifdef NEXTP8
#include "nextp8.h"
#endif

#ifdef USE_NEXTP8_AUDIO
#include "p8_audio_verilated.h"
/* MMIO wrapper macros for verilated audio - address is byte offset, value is 16-bit */
#define MMIO_WRITE(byte_addr, value) p8audio_verilated_mmio_write((byte_addr), (value))
#define MMIO_READ(byte_addr) p8audio_verilated_mmio_read((byte_addr))

#define _P8AUDIO_BASE          0x0
#define _P8AUDIO_VERSION       (_P8AUDIO_BASE + 0x0)
#define _P8AUDIO_CTRL          (_P8AUDIO_BASE + 0x2)
#define _P8AUDIO_SFX_BASE_HI   (_P8AUDIO_BASE + 0x4)
#define _P8AUDIO_SFX_BASE_LO   (_P8AUDIO_BASE + 0x6)
#define _P8AUDIO_MUSIC_BASE_HI (_P8AUDIO_BASE + 0x8)
#define _P8AUDIO_MUSIC_BASE_LO (_P8AUDIO_BASE + 0xa)
#define _P8AUDIO_HWFX40        (_P8AUDIO_BASE + 0xd)
#define _P8AUDIO_HWFX41        (_P8AUDIO_BASE + 0xf)
#define _P8AUDIO_HWFX42        (_P8AUDIO_BASE + 0x11)
#define _P8AUDIO_HWFX43        (_P8AUDIO_BASE + 0x13)
#define _P8AUDIO_SFX_CMD       (_P8AUDIO_BASE + 0x18)
#define _P8AUDIO_SFX_LEN       (_P8AUDIO_BASE + 0x1a)
#define _P8AUDIO_MUSIC_CMD     (_P8AUDIO_BASE + 0x1c)
#define _P8AUDIO_MUSIC_FADE    (_P8AUDIO_BASE + 0x1e)
#define _P8AUDIO_STAT46        (_P8AUDIO_BASE + 0x20)
#define _P8AUDIO_STAT47        (_P8AUDIO_BASE + 0x22)
#define _P8AUDIO_STAT48        (_P8AUDIO_BASE + 0x24)
#define _P8AUDIO_STAT49        (_P8AUDIO_BASE + 0x26)
#define _P8AUDIO_STAT50        (_P8AUDIO_BASE + 0x28)
#define _P8AUDIO_STAT51        (_P8AUDIO_BASE + 0x2a)
#define _P8AUDIO_STAT52        (_P8AUDIO_BASE + 0x2c)
#define _P8AUDIO_STAT53        (_P8AUDIO_BASE + 0x2e)
#define _P8AUDIO_STAT54        (_P8AUDIO_BASE + 0x30)
#define _P8AUDIO_STAT55        (_P8AUDIO_BASE + 0x32)
#define _P8AUDIO_STAT56        (_P8AUDIO_BASE + 0x34)
#define _P8AUDIO_STAT57        (_P8AUDIO_BASE + 0x36)
#else
/* Direct MMIO access for native femto8 audio - addr is a pointer */
#define MMIO_WRITE(addr, value) (*(volatile uint16_t*)(addr) = (value))
#define MMIO_READ(addr) (*(volatile uint16_t*)(addr))
#endif

#define EFFECT_MASK 0x7000
#define VOLUME_MASK 0x0E00
#define WAVEFORM_MASK 0x01C0
#define PITCH_MASK 0x003F

#define EFFECT_SHIFT 12
#define VOLUME_SHIFT 9
#define WAVEFORM_SHIFT 6

#ifdef NEXTP8
#define PCM_BUFFER_SIZE (_DA_MEMORY_SIZE / 2)
#else
#define PCM_BUFFER_SIZE 2048
#endif

enum
{
    SOUNDMODE_NONE,
    SOUNDMODE_SOUND,
    SOUNDMODE_MUSIC
};

typedef struct
{
    int pattern;
    uint8_t channel_mask;
} musicstate_t;

typedef struct
{
    int sound_mode;
    int sound_index;
    int sample;
    int position;
    int end;
} soundstate_t;

typedef struct
{
    int32_t index;
    int32_t channel;
    uint32_t start;
    uint32_t end;
} sound_t;

typedef struct
{
    int32_t index;
    int32_t fadems;
    int32_t mask;
} music_t;

typedef struct
{
    int sound_mode;

    union
    {
        sound_t sound;
        music_t music;
    };
} soundcommand_t;

enum
{
    TONE_C,
    TONE_CS,
    TONE_D,
    TONE_DS,
    TONE_E,
    TONE_F,
    TONE_FS,
    TONE_G,
    TONE_GS,
    TONE_A,
    TONE_AS,
    TONE_B
};

enum
{
    WAVEFORM_TRIANGLE,
    WAVEFORM_TILTEDSAW,
    WAVEFORM_SAW,
    WAVEFORM_SQUARE,
    WAVEFORM_PULSE,
    WAVEFORM_ORGAN,
    WAVEFORM_NOISE,
    WAVEFORM_PHASER
};

enum
{
    EFFECT_NONE,
    EFFECT_SLIDE,
    EFFECT_VIBRATO,
    EFFECT_DROP,
    EFFECT_FADEIN,
    EFFECT_FADEOUT,
    EFFECT_ARPEGGIOFAST,
    EFFECT_ARPEGGIOSLOW
};

const char *m_tone_map[] = {
    "C ", "C#", "D ", "D#", "E ", "F ", "F#", "G ", "G#", "A ", "A#", "B "};

const float m_tone_frequencies[] = {
    130.81f, 138.59f, 146.83f, 155.56f, 164.81f, 174.61f, 185.00f, 196.00f, 207.65f, 220.0f, 233.08f, 246.94f};

void render_sounds(int16_t *buffer, int total_samples);

#ifdef NEXTP8
int m_pcm_write_pos = 0;
#else
bool m_music_enabled = true;
bool m_sound_enabled = true;

soundcommand_t m_sound_buffer[SOUND_QUEUE_SIZE];

queue_t m_sound_queue = {
    .data_buf = m_sound_buffer,
    .elements_num_max = SOUND_QUEUE_SIZE,
    .elements_size = sizeof(soundcommand_t),
};

#ifndef OS_BAREMETAL
pthread_mutex_t m_sound_queue_mutex;
#endif

soundstate_t m_channels[CHANNEL_COUNT];
musicstate_t m_music_state;

uint8_t m_pcm_buffer[PCM_BUFFER_SIZE];
int m_pcm_write_pos = 0;
int m_pcm_read_pos = 0;
int m_pcm_buffered = 0;
int m_pcm_repeat = 0;
int16_t m_pcm_dampen = 0;

/* Global volume multiplier for SDL audio (0-255, top 4 bits used) */
int16_t m_global_volume = 0x80;  /* Default: 0x80 = 53% of maximum */

#ifdef SDL
SDL_AudioSpec m_audio_spec;
#endif

void audio_callback(void *userdata, uint8_t *cbuffer, int length)
{
    render_sounds((int16_t *)cbuffer, length / sizeof(int16_t));
}
#endif

void audio_init()
{
#ifdef USE_NEXTP8_AUDIO
    p8audio_verilated_init();
    MMIO_WRITE(_P8AUDIO_SFX_BASE_HI, MEMORY_SFX >> 16);
    MMIO_WRITE(_P8AUDIO_SFX_BASE_LO, MEMORY_SFX & 0xFFFF);
    MMIO_WRITE(_P8AUDIO_MUSIC_BASE_HI, MEMORY_MUSIC >> 16);
    MMIO_WRITE(_P8AUDIO_MUSIC_BASE_LO, MEMORY_MUSIC & 0xFFFF);
    MMIO_WRITE(_P8AUDIO_CTRL, 1); // enable audio subsystem
#elif defined(NEXTP8)
    MMIO_WRITE(_P8AUDIO_SFX_BASE_HI, ((uint32_t)m_memory + MEMORY_SFX) >> 16);
    MMIO_WRITE(_P8AUDIO_SFX_BASE_LO, ((uint32_t)m_memory + MEMORY_SFX) & 0xFFFF);
    MMIO_WRITE(_P8AUDIO_MUSIC_BASE_HI, ((uint32_t)m_memory + MEMORY_MUSIC) >> 16);
    MMIO_WRITE(_P8AUDIO_MUSIC_BASE_LO, ((uint32_t)m_memory + MEMORY_MUSIC) & 0xFFFF);
    MMIO_WRITE(_P8AUDIO_CTRL, 1); // enable audio subsystem

    // 5512.5 Hz
    MMIO_WRITE(_DA_PERIOD, _DA_CLKS_PER_SECOND * 2 / 11025);
    MMIO_WRITE(_DA_CONTROL, (1 << 0) | (1 << 8));
#else
    _queue_init(&m_sound_queue);
#endif
#if !defined(NEXTP8)
    m_audio_spec.freq = SAMPLE_RATE;
    m_audio_spec.format = AUDIO_S16SYS;
    m_audio_spec.channels = 1;
    m_audio_spec.samples = SOUND_BUFFER_SIZE;
    m_audio_spec.userdata = NULL;
    m_audio_spec.callback = audio_callback;

    int ret = SDL_OpenAudio(&m_audio_spec, &m_audio_spec);

    if (ret != 0)
    {
        printf("Error on SDL_OpenAudio()\n");
#ifdef USE_NEXTP8_AUDIO
        exit(1);
#endif
    }

    SDL_PauseAudio(0);
#endif
}

void audio_resume()
{
#if defined(NEXTP8) || defined(USE_NEXTP8_AUDIO)
    MMIO_WRITE(_P8AUDIO_CTRL, 1);
#endif
#ifdef NEXTP8
    MMIO_WRITE(_DA_CONTROL, (1 << 0) | (1 << 8));
#else
    SDL_PauseAudio(0);
#endif
}

void audio_pause()
{
#if defined(NEXTP8) || defined(USE_NEXTP8_AUDIO)
    MMIO_WRITE(_P8AUDIO_CTRL, 0);
#endif
#ifdef NEXTP8
    MMIO_WRITE(_DA_CONTROL, 0);
#else
    SDL_PauseAudio(1);
#endif
}

void audio_close()
{
#if defined(NEXTP8) || defined(USE_NEXTP8_AUDIO)
    MMIO_WRITE(_P8AUDIO_CTRL, 0);
#endif
#ifdef NEXTP8
    MMIO_WRITE(_DA_CONTROL, 0);
#else
    SDL_CloseAudio();
#endif
#ifdef USE_NEXTP8_AUDIO
    p8audio_verilated_close();
#endif
}

void audio_sound(int32_t index, int32_t channel, uint32_t start, uint32_t length)
{
#if defined(NEXTP8) || defined(USE_NEXTP8_AUDIO)
    MMIO_WRITE(_P8AUDIO_HWFX40, *(uint8_t *)(m_memory + 0x5f40));
    MMIO_WRITE(_P8AUDIO_HWFX41, *(uint8_t *)(m_memory + 0x5f41));
    MMIO_WRITE(_P8AUDIO_HWFX42, *(uint8_t *)(m_memory + 0x5f42));
    MMIO_WRITE(_P8AUDIO_HWFX43, *(uint8_t *)(m_memory + 0x5f43));
    /* The core stores 6 bits: saturate rather than wrap (64 would mean no
     * limit, 65 one note). Non-looping SFX end at note 32 anyway. */
    MMIO_WRITE(_P8AUDIO_SFX_LEN, length > 63 ? 63 : length);
    /* Bit 15 is the trigger bit; without it the RTL ignores the write. */
    MMIO_WRITE(_P8AUDIO_SFX_CMD, 0x8000 | (index & 0x3f) | ((channel & 0x7) << 12) | ((start & 0x3f) << 6));
#else
    soundcommand_t sound_command;
    sound_command.sound_mode = SOUNDMODE_SOUND;
    sound_command.sound.index = index;
    sound_command.sound.channel = channel;
    sound_command.sound.start = start;
    /* Length 0 means no limit: play to the end of the SFX */
    sound_command.sound.end = length ? start + length : 32;

    if (index == -1)
    {
        if (channel >= 0 && channel < CHANNEL_COUNT)
            m_channels[channel].sound_mode = SOUNDMODE_NONE;
    }
    else if (index >= 0 && index < SOUND_COUNT)
    {
        uint8_t speed = m_memory[MEMORY_SFX + 68 * index + 64 + 1];
        int sample_per_tick = (SAMPLE_RATE / 128) * (speed + 1);

        if (channel == -2)
        {
            for (int i = 0; i < CHANNEL_COUNT; i++)
            {
                soundstate_t *state = &m_channels[i];
                if (state->sound_index == index)
                    state->sound_mode = SOUNDMODE_NONE;
            }
        }
        else if (channel == -1)
        {
            for (int i = 0; i < CHANNEL_COUNT; i++)
            {
                if (m_channels[i].sound_mode == SOUNDMODE_NONE)
                {
                    channel = i;
                    break;
                }
            }
        }

        if (channel >= 0 && channel < CHANNEL_COUNT)
        {
            soundstate_t *state = &m_channels[channel];
            state->sound_mode = SOUNDMODE_SOUND;
            state->sound_index = index;
            state->sample = start;
            state->end = sound_command.sound.end;
            state->position = start * sample_per_tick;
        }
    }

#ifndef OS_BAREMETAL
    pthread_mutex_lock(&m_sound_queue_mutex);
#endif
    queue_add_back(&m_sound_queue, &sound_command);
#ifndef OS_BAREMETAL
    pthread_mutex_unlock(&m_sound_queue_mutex);
#endif
#endif
}

void audio_music(int32_t index, int32_t fadems, int32_t mask)
{
#if defined(NEXTP8) || defined(USE_NEXTP8_AUDIO)
    MMIO_WRITE(_P8AUDIO_HWFX40, *(uint8_t *)(m_memory + 0x5f40));
    MMIO_WRITE(_P8AUDIO_HWFX41, *(uint8_t *)(m_memory + 0x5f41));
    MMIO_WRITE(_P8AUDIO_HWFX42, *(uint8_t *)(m_memory + 0x5f42));
    MMIO_WRITE(_P8AUDIO_HWFX43, *(uint8_t *)(m_memory + 0x5f43));
    MMIO_WRITE(_P8AUDIO_MUSIC_FADE, (fadems * 2205 / 1000) & 0xffff);
    MMIO_WRITE(_P8AUDIO_MUSIC_CMD, ((index & 0x3f) << 7) | ((mask & 0xf) << 3));
#else
    soundcommand_t sound_command;
    sound_command.sound_mode = SOUNDMODE_MUSIC;
    sound_command.music.index = index;
    sound_command.music.fadems = fadems;
    sound_command.music.mask = mask;

    if (index == -1)
    {
        for (int i = 0; i < CHANNEL_COUNT; i++)
            m_channels[i].sound_mode = SOUNDMODE_NONE;
        m_music_state.pattern = -1;
        m_music_state.channel_mask = 0;
    }
    else
    {
        m_music_state.pattern = index;
        m_music_state.channel_mask = mask;

        for (int i = 0; i < CHANNEL_COUNT; i++)
        {
            uint8_t channel_data = m_memory[MEMORY_MUSIC + 4 * m_music_state.pattern + i];
            bool enabled = (channel_data & (1 << 6)) == 0;
            if (enabled)
            {
                m_channels[i].sound_mode = SOUNDMODE_MUSIC;
                m_channels[i].sound_index = channel_data & 0x7F;
                m_channels[i].sample = 0;
                m_channels[i].position = 0;
                m_channels[i].end = 31;
            }
            else
            {
                m_channels[i].sound_mode = SOUNDMODE_NONE;
            }
        }
    }

#ifndef OS_BAREMETAL
    pthread_mutex_lock(&m_sound_queue_mutex);
#endif
    queue_add_back(&m_sound_queue, &sound_command);
#ifndef OS_BAREMETAL
    pthread_mutex_unlock(&m_sound_queue_mutex);
#endif
#endif
}

void audio_stop()
{
    audio_music(-1, 0, 0);
    audio_sound(-1, 0, 0, 0);
}

int32_t audio_stat(int32_t index)
{
#if defined(NEXTP8) || defined(USE_NEXTP8_AUDIO)
    if (index >= 46 && index <= 57)
        return MMIO_READ(_P8AUDIO_STAT46 + (index - 46) * 2);
    else if (index >= 16 && index <= 26)
        return MMIO_READ(_P8AUDIO_STAT46 + (index - 16) * 2);
#else
    if (index >= 16 && index <= 19)
    {
        int channel = index - 16;
        if (m_channels[channel].sound_mode == SOUNDMODE_NONE)
            return -1;
        return m_channels[channel].sound_index;
    }
    if (index >= 20 && index <= 23) {
        int channel = index - 20;
        if (m_channels[channel].sound_mode == SOUNDMODE_NONE)
            return -1;
        return m_channels[channel].position;
    }
    if (index >= 46 && index <= 49) {
        int channel = index - 46;
        if (m_channels[channel].sound_mode == SOUNDMODE_NONE)
            return -1;
        return m_channels[channel].sound_index;
    }
    if (index >= 50 && index <= 53) {
        int channel = index - 50;
        if (m_channels[channel].sound_mode == SOUNDMODE_NONE)
            return -1;
        return m_channels[channel].position;
    }
    if (index == 24 || index == 54) {
        bool any_music = false;
        for (int i = 0; i < CHANNEL_COUNT; ++i) {
            if (m_channels[i].sound_mode == SOUNDMODE_MUSIC) {
                any_music = true;
                break;
            }
        }
        return any_music ? m_music_state.pattern : -1;
    }
    if (index == 25 || index == 55) {
        bool any_music = false;
        for (int i = 0; i < CHANNEL_COUNT; ++i) {
            if (m_channels[i].sound_mode == SOUNDMODE_MUSIC) {
                any_music = true;
                break;
            }
        }
        return any_music ? m_music_state.pattern : -1;
    }
    if (index == 26 || index == 56) {
        int ticks = 0;
        for (int i = 0; i < CHANNEL_COUNT; ++i)
            if (m_channels[i].sound_mode == SOUNDMODE_MUSIC)
                ticks = MAX(ticks, m_channels[i].sample);
        return ticks;
    }
    if (index == 57) {
        for (int i = 0; i < CHANNEL_COUNT; ++i) {
            if (m_channels[i].sound_mode == SOUNDMODE_MUSIC)
                return 1;
        }
        return 0;
    }
#endif
    return 0;
}

#if !defined(NEXTP8) && !defined(USE_NEXTP8_AUDIO)
void update_channel(soundstate_t *channel)
{
    if (channel->sound_mode == SOUNDMODE_NONE)
        return;

    if (channel->sound_mode == SOUNDMODE_MUSIC)
    {
        if (channel->sample >= channel->end)
        {
            bool is_loop_begin = m_memory[MEMORY_MUSIC + 4 * m_music_state.pattern] & (1 << 7);
            bool is_loop_end = m_memory[MEMORY_MUSIC + 4 * m_music_state.pattern + 1] & (1 << 7);
            bool is_stop = m_memory[MEMORY_MUSIC + 4 * m_music_state.pattern + 2] & (1 << 7);
            if (is_stop)
            {
                return;
            }
            m_music_state.pattern++;
            if (is_loop_end || m_music_state.pattern == MUSIC_COUNT)
            {
                int i = m_music_state.pattern - 1;
                while (i >= 0)
                {
                    is_loop_begin = (m_memory[MEMORY_MUSIC + 4 * i] & (1 << 7));
                    if (is_loop_begin || i == 0)
                        break;
                    i--;
                }
                m_music_state.pattern = i;
            }
            for (int i = 0; i < CHANNEL_COUNT; i++)
            {
                uint8_t channel_data = m_memory[MEMORY_MUSIC + 4 * m_music_state.pattern + i];
                bool enabled = (channel_data & (1 << 6)) == 0;
                if (enabled)
                {
                    m_channels[i].sound_mode = SOUNDMODE_MUSIC;
                    m_channels[i].sound_index = channel_data & 0x7F;
                    m_channels[i].sample = 0;
                    m_channels[i].position = 0;
                    m_channels[i].end = 31;
                }
                else
                    m_channels[i].sound_mode = SOUNDMODE_NONE;
            }
        }
    }
    else if (channel->sound_mode == SOUNDMODE_SOUND)
    {
        if (channel->sample >= channel->end)
            channel->sound_mode = SOUNDMODE_NONE;
    }
}

void update_sound_queue()
{
#ifndef OS_BAREMETAL
    pthread_mutex_lock(&m_sound_queue_mutex);
#endif

    soundcommand_t sound_command;

    while (queue_get_front(&m_sound_queue, &sound_command))
    {
        if (sound_command.sound_mode == SOUNDMODE_SOUND)
        {
            sound_t *sound = &sound_command.sound;

            if (sound->index == -1)
            {
                if (sound->channel >= 0 && sound->channel < CHANNEL_COUNT)
                    m_channels[sound->channel].sound_mode = SOUNDMODE_NONE;
                continue;
            }
            else if (sound->index == -2)
                continue;
            else if (sound->channel == -2)
            {
                for (int i = 0; i < CHANNEL_COUNT; i++)
                {
                    soundstate_t *channel = &m_channels[i];

                    if (channel->sound_index == sound->index)
                        channel->sound_mode = SOUNDMODE_NONE;
                }
                continue;
            }
            else if (sound->channel == -1)
            {
                for (int i = 0; i < CHANNEL_COUNT; i++)
                {
                    if (m_channels[i].sound_mode == SOUNDMODE_NONE)
                    {
                        sound->channel = i;
                        break;
                    }
                }
            }
            if (sound->channel >= 0 && sound->channel < CHANNEL_COUNT && sound->index >= 0 && sound->index < SOUND_COUNT)
            {
                soundstate_t *channel = &m_channels[sound->channel];
                uint8_t speed = m_memory[MEMORY_SFX + 68 * sound->index + 64 + 1];
                int sample_per_tick = (SAMPLE_RATE / 128) * (speed + 1);
                channel->sound_mode = SOUNDMODE_SOUND;
                channel->sound_index = sound->index;
                channel->end = sound->end;
                channel->sample = sound->start;
                channel->position = sound->start * sample_per_tick;
            }
        }
        else if (sound_command.sound_mode == SOUNDMODE_MUSIC)
        {
            music_t *music = &sound_command.music;

            if (music->index == -1)
            {
                for (int i = 0; i < CHANNEL_COUNT; i++)
                    m_channels[i].sound_mode = SOUNDMODE_NONE;
            }
            else
            {
                m_music_state.pattern = music->index;
                m_music_state.channel_mask = music->mask;
                for (int i = 0; i < CHANNEL_COUNT; i++)
                {
                    uint8_t channel_data = m_memory[MEMORY_MUSIC + 4 * m_music_state.pattern + i];
                    bool enabled = (channel_data & (1 << 6)) == 0;
                    if (enabled)
                    {
                        m_channels[i].sound_mode = SOUNDMODE_MUSIC;
                        m_channels[i].sound_index = channel_data & 0x7F;
                        m_channels[i].sample = 0;
                        m_channels[i].position = 0;
                        m_channels[i].end = 31;
                    }
                    else
                    {
                        m_channels[i].sound_mode = SOUNDMODE_NONE;
                    }
                }
            }
        }
    }

#ifndef OS_BAREMETAL
    pthread_mutex_unlock(&m_sound_queue_mutex);
#endif
}

float get_frequency(int pitch)
{
    int tone_index = pitch % 12;
    if (tone_index < 0)
        tone_index += 12;
    return m_tone_frequencies[tone_index] / 2 * (1 << (pitch / 12));
}

void render_sound(int waveform, int pitch, int volume, int position, int offset, int length, int16_t *buffer)
{
    int16_t amplitude = (int16_t)((MAX_VOLUME / 8) * volume);
    
    unsigned int frequency = (unsigned int)get_frequency(pitch);
    switch (waveform)
    {
    case WAVEFORM_TRIANGLE:
        dsp_triangle_wave(frequency, amplitude, 0, position, offset, length, buffer);
        break;
    case WAVEFORM_TILTEDSAW:
        dsp_tilted_sawtooth_wave(frequency, amplitude, 0, 0.85f, position, offset, length, buffer);
        break;
    case WAVEFORM_SAW:
        dsp_sawtooth_wave(frequency, amplitude, 0, position, offset, length, buffer);
        break;
    case WAVEFORM_SQUARE:
        dsp_square_wave(frequency, amplitude, 0, position, offset, length, buffer);
        break;
    case WAVEFORM_PULSE:
        dsp_pulse_wave(frequency, amplitude, 0, 1.0f / 3.0f, position, offset, length, buffer);
        break;
    case WAVEFORM_ORGAN:
        dsp_organ_wave(frequency, amplitude, 0, 0.5f, position, offset, length, buffer);
        break;
    case WAVEFORM_NOISE:
        dsp_noise(frequency, amplitude, position, offset, length, buffer);
        break;
    case WAVEFORM_PHASER:
        break;
    }
}
#endif

#ifndef NEXTP8
void render_sounds(int16_t *buffer, int total_samples)
{
#ifndef USE_NEXTP8_AUDIO
    update_sound_queue();
#endif

    memset(buffer, 0, sizeof(int16_t) * total_samples);

    // 0x5f2f == 1: audio engine is paused
    if (m_memory[MEMORY_AUDIO_PAUSE] == 1)
        return;

#ifdef USE_NEXTP8_AUDIO
    audio_callback_verilated(buffer, total_samples);
#else
    for (int i = 0; i < CHANNEL_COUNT; i++)
    {
        soundstate_t *channel = &m_channels[i];

        if ((channel->sound_mode == SOUNDMODE_MUSIC && m_music_enabled) || (channel->sound_mode == SOUNDMODE_SOUND && m_sound_enabled))
        {
            // uint8_t editor_mode = m_memory[MEMORY_SFX + 68 * channel->sound_index + 64];
            uint8_t speed = m_memory[MEMORY_SFX + 68 * channel->sound_index + 64 + 1];
            // uint8_t loop_start = m_memory[MEMORY_SFX + 68 * channel->sound_index + 64 + 2];
            // uint8_t loop_end = m_memory[MEMORY_SFX + 68 * channel->sound_index + 64 + 3];
            int sample_per_tick = (SAMPLE_RATE / 128) * (speed + 1);
            int index = 0;

            while (index < total_samples)
            {
                uint8_t data_lo = m_memory[MEMORY_SFX + 68 * channel->sound_index + channel->sample * 2];
                uint8_t data_hi = m_memory[MEMORY_SFX + 68 * channel->sound_index + channel->sample * 2 + 1];
                uint16_t data = (uint16_t)((data_hi << 8) | data_lo);
                // bool use_sfx = data & 0x8000;
                uint8_t effect = (data & EFFECT_MASK) >> EFFECT_SHIFT;
                uint8_t volume = (data & VOLUME_MASK) >> VOLUME_SHIFT;
                uint8_t waveform = (data & WAVEFORM_MASK) >> WAVEFORM_SHIFT;
                uint8_t pitch = data & PITCH_MASK;

                int length = MIN(total_samples - index, sample_per_tick - (channel->position % sample_per_tick));

                /* Apply effect: compute modified pitch and volume */
                int eff_pitch = pitch;
                int eff_volume = volume;
                if (effect != EFFECT_NONE)
                {
                    float t = (float)(channel->position % sample_per_tick) / (float)sample_per_tick;
                    switch (effect)
                    {
                    case EFFECT_SLIDE:
                    {
                        int prev_pitch = pitch;
                        if (channel->sample > 0)
                        {
                            uint8_t plo = m_memory[MEMORY_SFX + 68 * channel->sound_index + (channel->sample - 1) * 2];
                            uint8_t phi = m_memory[MEMORY_SFX + 68 * channel->sound_index + (channel->sample - 1) * 2 + 1];
                            prev_pitch = ((uint16_t)((phi << 8) | plo)) & PITCH_MASK;
                        }
                        eff_pitch = (int)(prev_pitch + (pitch - prev_pitch) * t);
                    }
                    break;
                    case EFFECT_VIBRATO:
                        eff_pitch = pitch + (int)(sinf(t * 2.0f * PI) * 1.0f);
                        break;
                    case EFFECT_DROP:
                        eff_pitch = (int)(pitch * (1.0f - t));
                        break;
                    case EFFECT_FADEIN:
                        eff_volume = (int)(volume * t);
                        break;
                    case EFFECT_FADEOUT:
                        eff_volume = (int)(volume * (1.0f - t));
                        break;
                    case EFFECT_ARPEGGIOFAST:
                    {
                        int phase = (int)(t * 4.0f) % 3;
                        if (phase == 1) eff_pitch = pitch + 4;
                        else if (phase == 2) eff_pitch = pitch + 7;
                    }
                    break;
                    case EFFECT_ARPEGGIOSLOW:
                    {
                        int phase = (int)(t * 2.0f) % 3;
                        if (phase == 1) eff_pitch = pitch + 4;
                        else if (phase == 2) eff_pitch = pitch + 7;
                    }
                    break;
                    }
                    if (eff_pitch < 0) eff_pitch = 0;
                    if (eff_pitch > 63) eff_pitch = 63;
                    if (eff_volume < 0) eff_volume = 0;
                    if (eff_volume > 7) eff_volume = 7;
                }

                render_sound(waveform, eff_pitch, eff_volume, channel->position, index, length, buffer);

                index += length;
                channel->position += length;
                channel->sample = channel->position / sample_per_tick;

                update_channel(channel);
            }
        }
    }
#endif

    const bool dampen_enabled = (m_memory[MEMORY_MISCFLAGS] & 0x20) == 0;

    for (int i = 0; i < total_samples; i++)
    {
        if (m_pcm_buffered > 0)
        {
            uint8_t pcm_sample = m_pcm_buffer[m_pcm_read_pos];
            int16_t sample16 = (int16_t)((pcm_sample - 128) * 256);

            if (dampen_enabled)
            {
                m_pcm_dampen = (sample16 + m_pcm_dampen * 3) / 4;
                buffer[i] = (int16_t)(buffer[i] + m_pcm_dampen);
            }
            else
            {
                buffer[i] = (int16_t)(buffer[i] + sample16);
            }

            m_pcm_repeat++;
            if (m_pcm_repeat >= 8)
            {
                m_pcm_repeat = 0;
                m_pcm_read_pos = (m_pcm_read_pos + 1) % PCM_BUFFER_SIZE;
                m_pcm_buffered--;
            }
        }
        else
        {
            m_pcm_repeat = 0;
            m_pcm_dampen = 0;
        }

        buffer[i] = (int16_t)((int32_t)buffer[i] * m_global_volume / 255);
    }
}
#endif

void audio_pcm_write(unsigned address, unsigned length)
{
#ifdef ENABLE_AUDIO
    if (address >= MEMORY_SIZE || length == 0)
        return;

    if (address + length > MEMORY_SIZE)
        length = MEMORY_SIZE - address;

#ifdef NEXTP8
    int16_t *da_memory = (int16_t *)_DA_MEMORY_BASE;

    for (uint32_t i = 0; i < length; i++)
    {
        uint8_t sample8 = m_memory[address + i];
        int16_t sample16 = (int16_t)((sample8 - 128) * 256);

        da_memory[m_pcm_write_pos] = sample16;
        m_pcm_write_pos = (m_pcm_write_pos + 1) % PCM_BUFFER_SIZE;
    }
#else
    if (length > PCM_BUFFER_SIZE - m_pcm_buffered)
        length = PCM_BUFFER_SIZE - m_pcm_buffered;

    for (uint32_t i = 0; i < length; i++)
    {
        m_pcm_buffer[m_pcm_write_pos] = m_memory[address + i];
        m_pcm_write_pos = (m_pcm_write_pos + 1) % PCM_BUFFER_SIZE;
        m_pcm_buffered++;
    }
#endif
#endif
}

int16_t audio_pcm_buffered()
{
#ifdef ENABLE_AUDIO
#ifdef NEXTP8
    uint16_t da_address = MMIO_READ(_DA_CONTROL);

    int buffered;
    if (m_pcm_write_pos >= da_address)
        buffered = m_pcm_write_pos - da_address;
    else
        buffered = PCM_BUFFER_SIZE - da_address + m_pcm_write_pos;

    return buffered;
#else
    return m_pcm_buffered;
#endif
#else
    return 0;
#endif
}

int16_t audio_pcm_app_buffer()
{
#ifdef ENABLE_AUDIO
    return PCM_BUFFER_SIZE / 4;
#else
    return 0;
#endif
}

void audio_set_volume(uint8_t volume)
{
#ifdef NEXTP8
    *(volatile uint8_t*)_VOLUME_CONTROL = volume;
#else
    m_global_volume = volume;
#endif
}

#endif
