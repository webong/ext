export function createVideoMotion(video: HTMLVideoElement, options: {
  /** At most one for each 75 ms of the video. `movement` is 0 for a still picture and 1 for black to white. */
  onSample(sample: { mediaTime: number; movement: number }): void;
  /** A pause, a seek, a change of speed or a gap in a live video. Stop what follows the movement. */
  onReset?(): void;
  /** Once, when it stops for any reason. `error` says why if the document may not read the video. */
  onEnd?(error?: Error): void;
}): { start(): void; stop(): void };
