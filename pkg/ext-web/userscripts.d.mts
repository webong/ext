export type UserscriptPlan = { id: string; revision: string; enabled: boolean; registration: { id: string; [key: string]: unknown } };
export function createUserscriptRegistry<T = unknown>(options: {
  native: { getScripts(): Promise<{ id: string }[]>; register(scripts: UserscriptPlan['registration'][]): Promise<void>; update(scripts: UserscriptPlan['registration'][]): Promise<void>; unregister(options: { ids: string[] }): Promise<void> };
  storage: { get(key: string): Promise<Record<string, unknown>>; set(values: Record<string, unknown>): Promise<void> };
  namespace: string;
  prepare(value: T): UserscriptPlan | Promise<UserscriptPlan>;
  authorize(action: 'install' | 'update' | 'remove', next: UserscriptPlan, previous?: UserscriptPlan): void | Promise<void>;
  onChange?(action: 'installed' | 'updated' | 'enabled' | 'disabled' | 'removed', plan: UserscriptPlan): void | Promise<void>;
}): {
  /**
   * The browser registration ID for a script ID: the namespaced prefix, then the ID with `.` and `_`
   * escaped to three characters each. Throws an error with code `invalid` when the ID is not valid or the
   * result would exceed 128 characters. The portable userscript rules allow an ID of 128 characters, so
   * the longest ID the registry can register depends on its namespace; call this from `prepare` to refuse
   * such a script before it is reviewed.
   */
  registrationId(id: string): string;
  availability(): Promise<boolean>; list(): Promise<UserscriptPlan[]>;
  install(value: T): Promise<UserscriptPlan>; update(value: T): Promise<UserscriptPlan>;
  setEnabled(id: string, enabled: boolean): Promise<UserscriptPlan>;
  remove(id: string): Promise<void>;
  reconcile(): Promise<{ restored: number; removed: number }>;
};

export type UserscriptPort = {
  sender?: { tab?: { id?: number } };
  onMessage: { addListener(listener: (message: any) => void): void; removeListener(listener: (message: any) => void): void };
  onDisconnect: { addListener(listener: () => void): void; removeListener(listener: () => void): void };
  postMessage(message: unknown): void;
  disconnect?(): void;
};
export type UserscriptEvent = { id: string; tabId: number } & (
  | { type: 'connected' | 'disconnected' }
  | { type: 'registered'; actions: string[] }
  | { type: 'event'; name: string; data: Record<string, unknown> });
export function createUserscriptHub(options: {
  channel: string;
  authorize(scriptId: string, tabId: number, port: UserscriptPort): boolean;
  onEvent?(event: UserscriptEvent): void | Promise<void>;
  timeoutMs?: number;
}): {
  attach(port: UserscriptPort): () => void;
  describe(scriptId: string, tabId: number): { connected: boolean; actions: string[] };
  call<T = unknown>(scriptId: string, tabId: number, action: string, input?: Record<string, unknown>): Promise<T>;
  close(): void;
};
export function connectUserscript(options: {
  port: UserscriptPort;
  channel: string;
  scriptId: string;
  actions?: Record<string, (input: any) => unknown>;
}): { emit(name: string, data?: Record<string, unknown>): void; close(): void };
