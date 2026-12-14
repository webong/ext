import type { Method } from './index.mjs';
import type { NativeEvent } from './native.mjs';
import type { StorageArea } from './workspace.mjs';

export const selectedTabContract: 'ext.web.selected/v1';
type PeerInput = Record<string, unknown>;
type DocumentOperations = {
  capabilities: readonly string[];
  methods: Partial<Record<string, (input: PeerInput, context: { signal: AbortSignal }) => unknown>>;
  close?(): void;
};
type TabNavigation = { tabId: number; frameId: number };
type DocumentTarget = { frameId?: number; documentId?: string };
type SessionRuleChanges = { removeRuleIds: number[]; addRules?: Record<string, unknown>[] };
type Listener<Args extends unknown[]> = {
  addListener(listener: (...args: Args) => unknown): void;
  removeListener(listener: (...args: Args) => unknown): void;
};
export type SelectedBrowser = {
  tabs: {
    get(tabId: number): Promise<{ url?: string }>;
    sendMessage(tabId: number, message: unknown, options?: DocumentTarget): Promise<unknown>;
    connect(tabId: number, options: DocumentTarget & { name: string }): unknown;
    onRemoved: NativeEvent<number>;
    onReplaced?: Listener<[number, number]>;
  };
  webNavigation: {
    getFrame(options: TabNavigation): Promise<{ url: string; documentId?: string } | null>;
    onCommitted: NativeEvent<TabNavigation>;
    onBeforeNavigate?: NativeEvent<TabNavigation>;
  };
  permissions: {
    contains(permissions: { origins?: string[]; permissions?: string[] }): Promise<boolean>;
    onRemoved: NativeEvent<unknown>;
  };
  scripting?: {
    executeScript(options: { target: { tabId: number; frameIds?: number[]; documentIds?: string[] }; files: string[] }): Promise<unknown>;
  };
  storage?: { local: StorageArea };
  declarativeNetRequest?: {
    getSessionRules(): Promise<Record<string, unknown>[]>;
    updateSessionRules(changes: SessionRuleChanges): Promise<void>;
    isRegexSupported(options: { regex: string; isCaseSensitive: boolean }): Promise<{ isSupported: boolean }>;
  };
};

type Target = { tabId: number; origin: string };
export type SelectedTabRequest = Target & { caller: string; methods?: string[]; scripts?: string[]; rules?: string[] };
export type SelectedTabGrant = Target & { version: typeof selectedTabContract; handle: string; methods: string[] };
export type SelectedTabPeer = {
  select(request: SelectedTabRequest): Promise<SelectedTabGrant>;
  call(operation: string, input: PeerInput, context: { caller: string; signal?: AbortSignal }): Promise<unknown>;
  revoke(handle: string): Promise<void>;
  revokeCaller(caller: string): Promise<void>;
  close(): Promise<void>;
};
export function createSelectedTabPeer(options: {
  browser: SelectedBrowser;
  receiverFile?: string;
  authorize(caller: string, operation: string, target: Target | undefined, context: { signal?: AbortSignal }): boolean | Promise<boolean>;
  networkNamespace?: string;
  networkRules?: Record<string, { id: number; pathname: string; resourceTypes: string[] }>;
  leaseMs?: number;
  onError?(error: unknown): void;
}): SelectedTabPeer;
export function selectedExtensionMethods(peer: SelectedTabPeer): Record<string, Method<any, any>>;
export function createSelectedDocument(options: {
  runtime: {
    id: string;
    onConnect: NativeEvent<any>;
    onMessage: Listener<[unknown, any, (reply: unknown) => void]>;
  };
  document: Document;
  scripts?: Record<string, (input: unknown, context: { signal: AbortSignal; document: Document }) => unknown>;
  createOperations?(): DocumentOperations;
}): { close(): void };
