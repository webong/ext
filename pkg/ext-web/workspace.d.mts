export type StorageArea = { get(keys: string | string[]): Promise<Record<string, unknown>>; set(values: Record<string, unknown>): Promise<void>; remove?(keys: string[]): Promise<void> };
export function createScopedStorage(options: { storage: StorageArea; namespace: string }): { get(keys: string[]): Promise<Record<string, unknown>>; set(values: Record<string, unknown>): Promise<void>; remove(keys: string[]): Promise<void> };
export type PackagedScript = { id: string; matches: string[]; excludeMatches?: string[]; files: string[]; runAt?: string; allFrames?: boolean; world?: 'ISOLATED' | 'MAIN'; persistAcrossSessions?: boolean };
export function createScriptRegistry(options: { scripting: { registerContentScripts(scripts: Record<string, unknown>[]): Promise<void>; unregisterContentScripts(options: { ids: string[] }): Promise<void> }; namespace: string; assetPrefix: string }): { id(key: string): string; register(spec: PackagedScript): Promise<string>; registerMany(specs: PackagedScript[]): Promise<string[]>; unregister(keys: string[]): Promise<void> };
type RuleChanges = { removeRuleIds: number[]; addRules?: Record<string, unknown>[] };
type RuleBackend =
  | { scope?: 'dynamic'; network: { getDynamicRules(): Promise<Record<string, unknown>[]>; updateDynamicRules(changes: RuleChanges): Promise<void> } }
  | { scope: 'session'; network: { getSessionRules(): Promise<Record<string, unknown>[]>; updateSessionRules(changes: RuleChanges): Promise<void> } };
export function createRuleRegistry(options: RuleBackend & { storage: StorageArea; namespace: string }): {
  list(): Promise<Record<string, unknown>[]>;
  /** `check` runs after the current rules are read and just before they change. If it throws, nothing changes. */
  install(rules: Record<string, unknown>[], options?: { check?: () => void | Promise<void> }): Promise<number[]>;
  remove(ids: number[], options?: { check?: () => void | Promise<void> }): Promise<number[]>;
  clear(): Promise<number[]>;
};
