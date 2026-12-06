
| Resampler | Music SNR <= 20 kHz, min / mean | <= 18 kHz, min | Tones | +-0.1 dB up to | Alias (48000 -> 44100) | x realtime 44100 -> 48000 | x realtime 48000 -> 44100 |
|---|---:|---:|---:|---:|---:|---:|---:|
| LXSRC f64 (default) | 152.3 / 152.9 dB | 152.7 dB | 149.0 dB | 21827 Hz | -151.6 dB | 1992 | 2043 |
| LXSRC f32 (default) | 134.6 / 134.7 dB | 135.0 dB | 134.0 dB | 21827 Hz | -137.5 dB | 3601 | 3643 |
| LXSRC f64 short | 152.3 / 152.9 dB | 152.7 dB | 149.0 dB | 21166 Hz | -137.8 dB | 2151 | 2168 |
| LXSRC f64 max | 152.3 / 152.9 dB | 152.7 dB | 149.0 dB | 21993 Hz | -150.2 dB | 1211 | 1227 |
| soxr VHQ | 98.0 / 108.2 dB | 108.6 dB | 92.1 dB | 20560 Hz | -152.3 dB | 1852 | 1426 |
| soxr HQ | 95.9 / 106.1 dB | 106.6 dB | 90.0 dB | 20505 Hz | -133.5 dB | 2183 | 2161 |
| ffmpeg soxr p28 | 98.0 / 108.2 dB | 108.6 dB | 92.1 dB | 20560 Hz | -152.3 dB | 193 | 190 |
| ffmpeg swr default | 66.7 / 76.1 dB | 101.8 dB | 101.6 dB | 19238 Hz | -15.4 dB | 207 | 208 |
| torchaudio kaiser_best | 91.4 / 97.9 dB | 110.7 dB | 108.1 dB | 20009 Hz | -78.0 dB | 1438 | 1418 |
| torchaudio default | 45.0 / 54.7 dB | 54.3 dB | 36.3 dB | 0 Hz | -8.3 dB | 1759 | 1864 |
| resampy kaiser_best | 53.7 / 62.6 dB | 129.8 dB | 130.8 dB | 19073 Hz | -89.8 dB | 29 | 39 |
| scipy resample_poly | 59.6 / 63.9 dB | 63.0 dB | 59.2 dB | 18907 Hz | -9.7 dB | 1159 | 1165 |
| scipy resample (FFT) | - | - | 109.9 dB | 22048 Hz | -136.7 dB | 606 | 648 |

| Resampler | Music SNR <= 20 kHz, min / mean | <= 18 kHz, min | Tones | +-0.1 dB up to | Alias (96000 -> 48000) | x realtime 48000 -> 96000 | x realtime 96000 -> 48000 |
|---|---:|---:|---:|---:|---:|---:|---:|
| LXSRC f64 (default) | 155.3 / 155.9 dB | 155.8 dB | 150.2 dB | 23758 Hz | -154.7 dB | 1123 | 1162 |
| LXSRC f32 (default) | 136.6 / 136.8 dB | 137.0 dB | 134.5 dB | 23758 Hz | -141.1 dB | 1950 | 2255 |
| LXSRC f64 short | 155.2 / 155.9 dB | 155.7 dB | 150.3 dB | 21479 Hz | -152.5 dB | 1733 | 1858 |
| LXSRC f64 max | 155.4 / 156.3 dB | 155.9 dB | 150.2 dB | 23938 Hz | -154.6 dB | 545 | 551 |
| soxr VHQ | 155.3 / 155.9 dB | 155.7 dB | 150.3 dB | 22378 Hz | -154.9 dB | 1861 | 2200 |
| soxr HQ | 135.5 / 136.4 dB | 135.7 dB | 134.6 dB | 22318 Hz | -142.5 dB | 2170 | 2574 |
| ffmpeg soxr p28 | 155.3 / 155.9 dB | 155.7 dB | 150.3 dB | 22378 Hz | -154.9 dB | 163 | 191 |
| ffmpeg swr default | 105.5 / 106.6 dB | 105.8 dB | 102.5 dB | 20939 Hz | -26.7 dB | 168 | 197 |
| torchaudio kaiser_best | 126.2 / 127.7 dB | 126.2 dB | 125.6 dB | 21779 Hz | -134.5 dB | 244 | 147 |
| torchaudio default | 54.8 / 62.4 dB | 64.7 dB | 36.3 dB | 0 Hz | -14.6 dB | 1049 | 1142 |
| resampy kaiser_best | 130.8 / 131.9 dB | 130.9 dB | 130.4 dB | 20759 Hz | -134.6 dB | 18 | 19 |
| scipy resample_poly | 66.4 / 70.0 dB | 66.4 dB | 59.9 dB | 20579 Hz | -17.0 dB | 595 | 713 |
| scipy resample (FFT) | - | - | 103.3 dB | 23998 Hz | -140.1 dB | 408 | 431 |

Speed only (same signals):
| LXSRC f64 sse2 path | 1639 | 1643 | 913 | 980 |
| LXSRC f32 sse2 path | 2820 | 2856 | 1616 | 1770 |
| LXSRC f64 generic C | 1146 | 1145 | 680 | 702 |
