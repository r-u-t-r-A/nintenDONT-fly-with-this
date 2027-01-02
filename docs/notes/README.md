# The lab notebook

These notes were written while the thing was being worked out, over two long days. They are kept as they were, wrong guesses included. **Where an early note and a later one disagree, the later one is right**, and [DEVELOPMENT.md](../DEVELOPMENT.md) describes how it works today.

"The user" is the person with the console and the camera. "Unverified" means exactly that. "Phase" is a version of the firmware patch.

| Note | About |
| --- | --- |
| [1](1-install.md) | Getting Linux onto the Switch, access over USB |
| [2](2-driver.md) | The Linux wifi driver, loading another firmware, sending it commands |
| [3](3-capture.md) | Finding the sample collector, and why the obvious routine is the wrong one |
| [4](4-readout.md) | First ideas for getting the samples out |
| [5](5-patch.md) | The patch: every changed byte, where it lives, the commands |
| [6](6-analysis.md) | Analysing the first recordings on a PC |
| [7](7-hardware-results.md) | First measurements on the console, first picture |
| [8](8-live-view.md) | First live picture, about one a second |
| [9](9-faster-readout.md) | Looking for something faster |
| [10](10-raceband.md) | Tuning to channels the firmware doesn't want |
| [11](11-faster-and-raceband-results.md) | **The main log**: from 3 pictures a second to every line. Long, in order of time |
| [12a](12a-dma-arm.md), [12b](12b-dma-microcode.md), [12c](12c-dma-prior-art.md), [12d](12d-dma-frame-body.md) | Four looks at the DMA question, before it worked |
| [13](13-hdzero-rate.md) | HDZero: which sample rate it needs, and which one the chip can deliver |
| [14](14-hdzero-filter.md) | HDZero: the newer decoder, the holes at restarts, and the receive filter |

Some things mentioned here aren't in the repository: recordings and pictures (they show somebody's home), downloaded reference sources (`refs/`), scratch files, and Broadcom's firmware. Most of the experiment scripts (`e10.py` and so on) have moved to `fw-patch/experiments/`.
