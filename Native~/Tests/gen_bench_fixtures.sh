#!/usr/bin/env bash
# Generates deterministic music-game audio fixtures (120 s multi-voice BGM + 0.5 s sharp-attack SFX)
# in OGG Vorbis, MP3 (LAME gapless), FLAC, and WAV at 48 kHz and 44.1 kHz for `una_device_probe field`.
set -euo pipefail

OUT="${1:-./bench_fixtures}"
mkdir -p "$OUT"

echo "Generating realistic 120s 150-BPM BGM and 0.5s sharp-attack SFX into $OUT..."

# 120 s stereo 48 kHz BGM (layered harmonics + rhythmic envelope so codecs see non-trivial content)
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i "aevalsrc=0.28*sin(2*PI*220*t)*(0.6+0.4*sin(2*PI*2.5*t))+0.18*sin(2*PI*330*t+0.3*sin(2*PI*5*t))+0.12*sin(2*PI*440*t)*exp(-4*mod(t,0.4))+0.08*sin(2*PI*880*t)*exp(-12*mod(t,0.2))|0.28*sin(2*PI*220.5*t)*(0.6+0.4*cos(2*PI*2.5*t))+0.18*sin(2*PI*329.6*t)+0.12*sin(2*PI*554.37*t)*exp(-4*mod(t,0.4))+0.08*sin(2*PI*659.25*t)*exp(-12*mod(t,0.2)):s=48000:d=120" \
  -c:a pcm_s16le "$OUT/bgm_48k_120s.wav"

ffmpeg -hide_banner -loglevel error -y -i "$OUT/bgm_48k_120s.wav" -ar 44100 -c:a pcm_s16le "$OUT/bgm_44k_120s.wav"
ffmpeg -hide_banner -loglevel error -y -i "$OUT/bgm_48k_120s.wav" -c:a libvorbis -q:a 5 "$OUT/bgm_48k_120s.ogg"
ffmpeg -hide_banner -loglevel error -y -i "$OUT/bgm_44k_120s.wav" -c:a libvorbis -q:a 5 "$OUT/bgm_44k_120s.ogg"
ffmpeg -hide_banner -loglevel error -y -i "$OUT/bgm_44k_120s.wav" -c:a libmp3lame -b:a 192k "$OUT/bgm_44k_120s.mp3"
ffmpeg -hide_banner -loglevel error -y -i "$OUT/bgm_48k_120s.wav" -c:a flac -compression_level 5 "$OUT/bgm_48k_120s.flac"

# 0.5 s sharp-attack hit SFX (48 kHz stereo)
ffmpeg -hide_banner -loglevel error -y \
  -f lavfi -i "aevalsrc=(0.65*sin(2*PI*1200*t)+0.25*sin(2*PI*2400*t))*exp(-14*t)|(0.65*sin(2*PI*1205*t)+0.25*sin(2*PI*2410*t))*exp(-14*t):s=48000:d=0.5" \
  -c:a pcm_s16le "$OUT/hit_48k.wav"

ffmpeg -hide_banner -loglevel error -y -i "$OUT/hit_48k.wav" -c:a libvorbis -q:a 5 "$OUT/hit_48k.ogg"
ffmpeg -hide_banner -loglevel error -y -i "$OUT/hit_48k.wav" -c:a libmp3lame -b:a 192k "$OUT/hit_48k.mp3"
ffmpeg -hide_banner -loglevel error -y -i "$OUT/hit_48k.wav" -c:a flac -compression_level 5 "$OUT/hit_48k.flac"

ls -lh "$OUT"
