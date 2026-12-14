import { PeerError } from './index.mjs';

export const CONTRACT = 'ext.web.selected/v1';
export const DOCUMENT_PORT = 'ext.web.selected.document/v1';
export const object = value => value !== null && typeof value === 'object' && !Array.isArray(value);
export const validName = value => typeof value === 'string' && /^[a-z][a-z0-9.-]{0,63}$/.test(value);

export function httpOrigin(value) {
  try {
    const url = new URL(value);
    if ((url.protocol === 'https:' || url.protocol === 'http:') && !url.username && !url.password) return url.origin;
  } catch {}
  throw new PeerError('denied', 'Only HTTP(S) origins may be selected');
}

export function originPermission(origin) {
  const url = new URL(origin);
  return `${url.protocol}//${url.hostname}/*`;
}
