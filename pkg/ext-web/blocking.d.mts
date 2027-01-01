import type { StorageArea } from './workspace.mjs';

export function createSiteBlocker(options: {
  network: {
    getDynamicRules(): Promise<any[]>;
    updateDynamicRules(changes: any): Promise<void>;
  };
  storage: StorageArea;
  /** Holds the one rule. Don't install other rules under it. */
  namespace: string;
  domains: readonly string[];
}): {
  enabled(url: string): Promise<boolean>;
  set(url: string, enabled: boolean, options?: { check?: () => void | Promise<void> }): Promise<boolean>;
};
