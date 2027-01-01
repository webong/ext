export type Cookie = {
  name: string; value: string; domain: string; path: string; sameSite: string; storeId: string;
  secure: boolean; httpOnly: boolean; hostOnly: boolean; session: boolean; expirationDate?: number;
  firstPartyDomain?: string; partitionKey?: { topLevelSite?: string; hasCrossSiteAncestor?: boolean } | null;
};
export type CookiePermissions = { permissions: string[]; origins: string[] };
export type CookieSelection = {
  storeId: string;
  /** The store must still be this tab's. */
  tabId?: number;
  sites: readonly string[];
  names: readonly string[];
  partition?: { topLevelSite: string };
  firstPartyDomain?: string;
};
export function createCookieReader(options?: {
  cookies?: { getAll(details: any): Promise<Cookie[]>; getAllCookieStores(): Promise<Array<{ id: string; tabIds?: number[] }>> };
  permissions?: { request(details: any): Promise<boolean>; contains(details: any): Promise<boolean> };
  partitions?: boolean;
  firstPartyDomains?: boolean;
}): {
  describe(selection: CookieSelection): Readonly<CookieSelection & { permissions: Readonly<CookiePermissions> }>;
  read(selection: CookieSelection, options?: { check?: () => void | Promise<void> }): Promise<Cookie[]>;
};
