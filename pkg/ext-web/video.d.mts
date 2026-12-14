export type VideoOperation = 'video.bind' | 'video.observe' | 'video.fullscreen.arm' | 'video.fullscreen.status' | 'video.release';

export interface SelectedVideo {
  video: string;
  expiresAt: number;
  fullscreen: boolean;
  observations: ('playback' | 'frame-timing')[];
}

export interface VideoObservation {
  currentTime: number | null;
  duration: number | null;
  width: number;
  height: number;
  paused: boolean;
  playbackRate: number | null;
  readyState: number;
  frame?: { mediaTime: number; presentedFrames: number } | null;
}

export interface VideoFullscreenStatus {
  state: 'idle' | 'armed' | 'requesting' | 'entered' | 'exited' | 'failed' | 'expired';
  entered: boolean;
  exited: boolean;
  playback: 'pending' | 'restored' | 'failed' | null;
}

export interface SelectedVideoOperations {
  capabilities: VideoOperation[];
  methods: Partial<{
    'video.bind': (input: unknown, context?: { signal?: AbortSignal }) => SelectedVideo;
    'video.observe': (input: unknown, context?: { signal?: AbortSignal }) => VideoObservation;
    'video.fullscreen.arm': (input: unknown, context?: { signal?: AbortSignal }) => VideoFullscreenStatus;
    'video.fullscreen.status': (input: unknown, context?: { signal?: AbortSignal }) => VideoFullscreenStatus;
    'video.release': (input: unknown, context?: { signal?: AbortSignal }) => Record<string, never>;
  }>;
  close(): void;
}

export function createSelectedVideoOperations(options?: { document?: Document; navigator?: Navigator }): SelectedVideoOperations;
