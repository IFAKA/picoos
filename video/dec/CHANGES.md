libavc v1.11.1 (Ittiam / Android, Apache-2.0, commit 95ad054), decoder and common code only, changed to fit a Pico 2 W:
smaller tables and buffers, no picture borders (edge pixels made when needed), decoded pictures handed out through
`app_frame`, one shared motion-vector buffer. The shared buffer is only correct when B pictures are skipped.
