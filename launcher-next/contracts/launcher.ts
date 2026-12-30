/** Wire version is independent of launcher and runtime versions. No Qt types. */
import type { HostServices } from "./services";
export const protocolVersion = 1 as const;
export type Page =
  | "Library"
  | "Home"
  | "Discover"
  | "Modules"
  | "Profiles"
  | "Captures"
  | "Downloads"
  | "Updates"
  | "Settings"
  | "Support"
  | "Network"
  | "Filesystem"
  | "Developer";
export interface Profile {
  id: string;
  name: string;
  description: string;
  region?: string;
  offline?: boolean;
  startupPage?: string;
  gamePath?: string;
  savePath?: string;
  screenshotPath?: string;
  isolatedSettings?: boolean;
  runtimeOverrides?: Record<string, unknown>;
  effectiveRuntimeSettings?: Record<string, unknown>;
  avatarPath?: string;
  avatarKey?: string;
  avatarFocalX?: number;
  avatarFocalY?: number;
  avatarZoom?: number;
}
export interface Dlc {
  id: string;
  name: string;
  path: string;
  verified: boolean;
  managed?: boolean;
  receiptVerified?: boolean;
  lastCheckedAt?: string;
  catalogId?: string;
}
export interface Game {
  titleUpdatePath?: string;
  preparation?: {
    nativeExtensionPath: string;
    moduleId: string;
    moduleVersion: string;
    outcome: string;
    preparedAt: string;
    cacheKey?: string;
  };
  runtimeOverrides?: Record<string, unknown>;
  moduleOverrides?: Record<string, Record<string, unknown>>;
  playCount?: number;
  totalPlayTimeMs?: number;
  fixtureActivity?: {
    playCount: number;
    totalPlayTimeMs: number;
    lastPlayed?: string;
  };
  media?: GameMedia[];
  id: string;
  title: string;
  module: string;
  description: string;
  favorite: boolean;
  lastPlayed: string | null;
  contentPath?: string;
  moduleId?: string;
  dlc?: Dlc[];
  verified?: boolean;
  addedAt?: string;
  managedCopies?: {
    root: string;
    originalPath: string;
    originalRetained: boolean;
    entryId: string;
    locationId?: string;
    type: "game" | "dlc";
    previous?: boolean;
  }[];
  tileArt?: string;
  heroArt?: string;
  tileArtFocalX?: number;
  tileArtFocalY?: number;
  heroArtFocalX?: number;
  heroArtFocalY?: number;
  contentReport?: {
    fixture: boolean;
    identified: boolean;
    integrityVerified: boolean;
    message: string;
  };
}
export interface GameMedia {
  missing?: boolean;
  id: string;
  name: string;
  sourcePath: string;
  sourceType: string;
  mediaId: string;
  discNumber: number;
  discCount: number;
  region: string;
  importMode: "kept" | "copied" | "moved";
  isPrimary: boolean;
  identityVerified: boolean;
}
export type ModuleSettingValue = string | number | boolean;
export interface ModuleSetting {
  id: string;
  label?: string;
  description?: string;
  type: string;
  default?: unknown;
  options?: (
    ModuleSettingValue | { label: string; value: ModuleSettingValue }
  )[];
  minimum?: number;
  maximum?: number;
}
export interface Module {
  repository?: string;
  id: string;
  name: string;
  version: string;
  path: string;
  enabled: boolean;
  schema: ModuleSetting[];
  settings: Record<string, unknown>;
  previousVersions?: { version: string; path: string }[];
  canUninstall?: boolean;
  compatibility?: {
    status: "unverified" | "incompatible";
    message: string;
    issues: string[];
    warnings: string[];
    binaryAbiVerified: false;
    platform: string;
  };
}
export interface Notification {
  id: string;
  title: string;
  message: string;
  programTitle?: boolean;
  read: boolean;
  time: string;
  severity?: string;
  repeatCount?: number;
  action?: LauncherIntent;
}
export type LauncherIntent =
  | { type: "navigate"; page: Page; targetId?: string; section?: string }
  | { type: "action"; name: string; data?: Record<string, unknown> };
export interface Capture {
  id: string;
  name: string;
  size: number;
  modified?: number;
  version?: string;
  viewable?: boolean;
}
export interface Job {
  id: string;
  gameId?: string;
  title: string;
  state: string;
  progress: number;
  error?: string;
  kind?: string;
  phase?: string;
  canCancel?: boolean;
  canRetry?: boolean;
  bytesDone?: number;
  bytesTotal?: number;
  cleanupError?: string;
  warning?: string;
  cleaningUp?: boolean;
  sourceName?: string;
  retryOf?: string;
  toolId?: string;
  commandLine?: string;
  outputFolder?: string;
  output?: string;
  outputTruncated?: boolean;
  exitCode?: number;
  errorCode?: string;
}
export interface Preferences {
  theme: "dark" | "light";
  reducedMotion: boolean;
  startPage: Page;
}
export interface ModuleRepository {
  repository: string;
  branch: string;
  official: boolean;
  enabled: boolean;
  state: string;
  lastError: string;
  lastChecked: string;
  entries: number;
}
export interface Multiplayer {
  mode: "offline" | "systemLink" | "xenonNetwork";
  peers: string[];
  adapterAddress: string;
  displayName: string;
}
export interface DeveloperArea {
  toolsDirectory: string;
  sourceCheckout: string;
  pythonPath: string;
  prepareToolPath: string;
  prepare: {
    available: boolean;
    path: string;
    source: string;
    problem: string;
  };
  tools: { id: string; available: boolean; path: string }[];
}
export interface CatalogEntry {
  official?: boolean;
  updatesBlocked?: boolean;
  conflicts?: string[];
  branch?: string;
  id: string;
  name: string;
  description: string;
  repository: string;
  repositoryUrl: string;
  publisher: string;
  verified: boolean;
  hostKey: string;
  assetName: string;
  launcher?: {
    gameTitle?: string;
    description?: string;
    tileArt?: string;
    heroArt?: string;
  };
  dlc?: {
    id: string;
    name: string;
    description?: string;
    category?: string;
    group?: string;
    identityStatus?: string;
  }[];
}
export interface Release {
  version: string;
  name: string;
  notes: string;
  url: string;
  prerelease: boolean;
  publishedAt: string;
  asset?: { name: string; url: string; size: number; sha256: string } | null;
}
export interface UpdateState {
  state: string;
  release?: Release | null;
  lastError?: string;
  lastChecked?: string;
  installedVersion?: string;
  downloadVersion?: string;
  busy?: boolean;
  canCheck?: boolean;
  canDownload?: boolean;
  canInstall?: boolean;
  updateAvailable?: boolean;
}
export interface UpdateHistory {
  id: string;
  moduleId: string;
  action: string;
  outcome: string;
  message: string;
  time: string;
}
export interface Community {
  name: string;
  discordUrl: string;
  projectUrl: string;
  presenceProvider: string;
  consentVersion: string;
  presence: {
    enabled: boolean;
    requestedEnabled: boolean;
    suppressed: boolean;
    providerAvailable: boolean;
    providerStatus: string;
    connected: boolean;
    published: boolean;
    showGameTitle: boolean;
    lastPublishError: string;
    activity: { details: string; state: string };
  };
}
export interface Snapshot {
  developmentDemo?: boolean;
  moduleRepositories?: ModuleRepository[];
  multiplayer?: Multiplayer;
  developer?: DeveloperArea;
  community?: Community;
  cache?: {
    configuredPath: string;
    effectivePath: string;
    pending: boolean;
    previousLocations: string[];
  };
  application?: {
    version: string;
    platform: string;
    architecture: string;
    protocolVersion: number;
  };
  locations?: {
    destinations: {
      id: string;
      key: string;
      label: string;
      defaultPath: string;
      configuredPath: string;
      effectivePath: string;
      invalid: boolean;
      description?: string;
    }[];
    fixed: {
      id: string;
      label: string;
      path: string;
      description: string;
      legacyKey: string;
      legacyConfiguredPath: string;
    }[];
  };
  activitySummary?: {
    playCount: number;
    totalPlayTimeMs: number;
    fixturePlayCount: number;
    fixturePlayTimeMs: number;
  };
  dlcCatalog?: Record<
    string,
    {
      dlcId: string;
      name: string;
      description: string;
      version: string;
      contentIds: string[];
      category: string;
      group: string;
    }[]
  >;
  revision: number;
  mode: "preview" | "native";
  profiles: Profile[];
  activeProfileId: string;
  games: Game[];
  preferences: Preferences;
  lastPage?: Page;
  runtimeServices?: HostServices;
  serviceResult?: {
    command: string;
    result: Record<string, unknown>;
    jobId: string;
    fixture: boolean;
  };
  capabilities: {
    runtime: boolean;
    importContent: boolean;
    modules: boolean;
    captures: boolean;
    online?: boolean;
    networkFixture?: boolean;
  };
  runtimeConnection?: {
    configuredPath: string;
    effectivePath: string;
    source: "fixture" | "command-line" | "saved" | "beside-launcher";
    available: boolean;
    fixture: boolean;
    locked: boolean;
    protocolVersion: number;
  };
  settings?: Record<string, unknown>;
  modules?: Module[];
  notifications?: Notification[];
  history?: {
    id: string;
    gameId?: string;
    mediaId?: string;
    durationMs?: number;
    reachedRunning?: boolean;
    title: string;
    time: string;
    state: string;
    fixture?: boolean;
  }[];
  jobs?: Job[];
  captures?: Capture[];
  captureFolderPath?: string;
  captureScan?: { state: string; truncated: boolean; error?: string };
  migration?: {
    id: string;
    state: string;
    source: string;
    counts: Record<
      "profiles" | "avatars" | "games" | "modules" | "settings" | "skipped",
      number
    >;
    warnings: string[];
    changes?: Record<string, string[]>;
    replaceSettings: boolean;
    activateProfile: boolean;
    backupPath?: string;
  };
  catalog?: {
    state: string;
    entries: CatalogEntry[];
    lastError?: string;
    lastChecked?: string;
    errors?: string[];
  };
  moduleUpdates?: Record<string, UpdateState>;
  launcherUpdate?: UpdateState;
  updateHistory?: UpdateHistory[];
  storagePath?: string;
  session?: {
    sessionId?: string;
    gameId?: string;
    title?: string;
    state: string;
    fixture: boolean;
    lastError?: string;
    logTail?: string;
    phaseMessage?: string;
    errorCategory?: string;
    startedAtEpochMs?: number;
    endedAtEpochMs?: number;
  };
  recovery?: {
    previousUncleanExit: boolean;
    safeMode: boolean;
    pendingIncident?: boolean;
    consecutiveUncleanStarts?: number;
    automaticSafeMode?: boolean;
    automaticSafeModeReason?: "" | "startup-failure" | "repeated-unclean";
    previousPhase?: string;
    currentPhase?: string;
  };
}
export interface Commands {
  "community.state": { input: Record<string, never>; output: Community };
  "community.refresh": { input: Record<string, never>; output: Community };
  "application.snapshot": { input: Record<string, never>; output: Snapshot };
  "profiles.create": {
    input: Partial<Omit<Profile, "id">> & { name: string };
    output: Snapshot;
  };
  "profiles.activate": { input: { id: string }; output: Snapshot };
  "profiles.remove": { input: { id: string }; output: Snapshot };
  "settings.update": { input: Partial<Preferences>; output: Snapshot };
  "library.favorite": {
    input: { id: string; favorite: boolean };
    output: Snapshot;
  };
  "library.import": { input: Record<string, never>; output: Snapshot };
  "session.launch": { input: { gameId: string }; output: { jobId: string } };
  "launcher.action": {
    input: { action: string; data: Record<string, unknown> };
    output: Snapshot;
  };
  "native.dialog": {
    input: { mode: "open" | "multiple" | "folder" | "save" };
    output: { paths: string[] };
  };
}
export type Command = keyof Commands;
export interface Request<K extends Command = Command> {
  version: typeof protocolVersion;
  id: string;
  command: K;
  payload: Commands[K]["input"];
}
export type Response<T> =
  | { version: 1; id: string; ok: true; data: T }
  | {
      version: 1;
      id: string;
      ok: false;
      error: { code: string; message: string };
    };
export interface Transport {
  subscribe?(listener: (revision: number) => void): () => void;
  request<K extends Command>(
    command: K,
    input: Commands[K]["input"],
  ): Promise<Commands[K]["output"]>;
}
