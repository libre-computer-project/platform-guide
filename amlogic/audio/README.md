# Amlogic audio

The audio fabric on the A311D and S905D3 moves PCM between memory and the
board's audio interfaces. It is exposed through ALSA as one sound card per
board, with playback and capture PCMs.

## Supported boards

| Board | SoC | ALSA card |
|-------|-----|-----------|
| AML-A311D-CC (Alta)         | A311D  | `aplay -l` lists the card and its PCMs |
| AML-A311D-CM (Alta CM)      | A311D  | as above |
| AML-S905D3-CC (Solitude)    | S905D3 | as above |
| AML-S905D3-CM (Solitude CM) | S905D3 | as above |

## Multichannel TDM

| Property | Value |
|----------|-------|
| Channels | up to 32 (4 lanes × 8 slots) |
| Sample format | S32_LE |
| Sample rate | up to 192 kHz |
| Data path | bit-exact, checked sample by sample through a TDM loopback on Alta and Solitude (sample correctness; for uninterrupted streaming see [Kernel](#kernel)) |

The interfaces use the standard ALSA PCM API (`snd_pcm_open`,
`snd_pcm_hw_params`, `snd_pcm_writei` / `snd_pcm_readi`). Lane and slot
layout come from the board's device tree or a
[libretech-wiring-tool](https://github.com/libre-computer-project/libretech-wiring-tool)
overlay.

## Kernel

Uninterrupted audio (no xruns, bit-exact, bounded latency) is supported
only on the real-time kernel series, package
`linux-image-lc-rt-rolling-lts-arm64`, and only for the configurations
we have tested on it. Tested so far, on AML-S905D3-CC (Solitude):

| Channels | Format | Rate | Period | Buffer |
|----------|--------|------|--------|--------|
| 32 | S32_LE | 192 kHz | 1024 frames | 4 periods (2) |
| 8 | S32_LE | 48 kHz | 16 frames | 3 periods (1) |

(1) Tested with the audio interrupts on CPU 1, the Ethernet interrupt
on CPU 3, and a client that reads the hardware position before each
write, with the CPU clock held at 1.2 GHz under a CPU, memory,
context-switch, timer and socket stress load.

(2) Playback with 4 periods, capture with 5.

This covers a die below 80 °C; at 80 °C and above, see
[Thermal behaviour](#thermal-behaviour). No A311D configuration has
been tested on it yet. Everything else is best effort, including every
configuration on other kernels: a kernel without real-time preemption can
delay the audio interrupt for several milliseconds, for example while it
writes a line to the serial console, and a short buffer can then run dry.
Audio driver defects are fixed on every kernel.

## Thermal behaviour

DRAM needs more frequent refresh as it gets hotter. The board keeps refresh
in step with the memory's temperature, and that takes priority over audio:

- **Die below 80 °C:** refresh is raised for the duration of a stream, so
  DRAM refresh itself does not interrupt playback or capture.
- **Die at 80 °C and above:** while a stream plays, the board reads the
  DRAM's own temperature once a second. With little other memory traffic,
  playback stays bit-exact through nearly all readings. With heavy
  concurrent memory traffic, each reading can put a discontinuity of a few
  milliseconds into the playing stream. A reading can also shift the stream
  by up to two frames, which is heard as a single click.

To keep refresh from interrupting playback on a board that runs hot under memory load, keep its die below
80 °C, for example with a heatsink. The die temperature can be read from
`/sys/class/thermal` (see the [thermal example](../../examples/thermal/thermal.c)).
