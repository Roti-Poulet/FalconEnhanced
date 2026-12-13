// The launcher's whole state, as the native side (launcher/src/app.cpp) sends it. The UI only draws this and sends messages back.

export type Phase = 'boot' | 'setup' | 'signin' | 'home';

export interface ErrorInfo {
  code: string;
  message: string;
}

export interface StepState {
  id: string;
  label: string;
  status: 'pending' | 'active' | 'done' | 'error' | 'skipped';
  detail: string;
}

export interface Account {
  name: string;
  uuid: string;
  owns: boolean;
  hasProfile: boolean;
  /** The player's head as a data: address (a small PNG); empty when there is no skin to show. */
  avatar: string;
}

/** A file in the mods folder that is an optimization mod (or needs one): Falcon does not support those, whoever put them there. */
export interface BlockedMod {
  file: string;
  name: string;
  reason: string;
}

export interface InstalledMod {
  title: string;
  version: string;
  file: string;
  loader: string;
}

/** One mod of a search on Modrinth. `icon` is a data: address (empty when there is none): the page may not load pictures from the network itself. */
export interface ModHit {
  projectId: string;
  slug: string;
  title: string;
  description: string;
  author: string;
  icon: string;
  downloads: number;
  categories: string[];
  /** An optimization mod (Sodium and the like) or one that needs one: not compatible with Falcon, never will be, so it is not installed. */
  blocked?: boolean;
  blockedReason?: string;
}

export interface ModSearchResult {
  hits: ModHit[];
  offset: number;
  limit: number;
  total: number;
  query: string;
  /** Set when a newer search replaced this one: the page ignores the answer. */
  superseded?: boolean;
}

/** One shader pack of a search on Modrinth. `icon` is a data: address (empty when there is none). */
export interface ShaderListing {
  projectId: string;
  slug: string;
  title: string;
  description: string;
  author: string;
  icon: string;
  downloads: number;
  categories: string[];
}

/** Result of a shader search on Modrinth. */
export interface ShaderSearchResult {
  hits: ShaderListing[];
  offset: number;
  limit: number;
  total: number;
  query: string;
  superseded?: boolean;
}

/** An installed shader pack. */
export interface ShaderPackInfo {
  id: string;
  name: string;
  description: string;
  author: string;
  version: string;
  icon: string;
  iris: boolean;
  native: boolean;
}

export interface LauncherState {
  phase: Phase;
  app: { version: string; mock: boolean; gameVersion: string; clientBundled: boolean; gameDir: string; platform: 'windows' | 'linux' | 'macos' };
  setup: { steps: StepState[]; error: ErrorInfo | null };
  auth: {
    configured: boolean;
    status: 'signedOut' | 'working' | 'waiting' | 'signedIn';
    message: string;
    error: ErrorInfo | null;
  };
  account: Account | null;
  game: {
    status: 'unknown' | 'missing' | 'ready' | 'working' | 'running';
    phase: string;
    label: string;
    done: number;
    total: number;
    error: ErrorInfo | null;
    version: string;
    data: boolean;
  };
  settings: { keepOpen: boolean; autoUpdate: boolean };
  mods: { dir: string; gameVersion: string; installed: Record<string, InstalledMod>; busy: Record<string, string>; blocked: BlockedMod[] };
  shaders: { dir: string; gameVersion: string; installed: Record<string, ShaderPackInfo>; busy: Record<string, string>; enabled: string };
}

