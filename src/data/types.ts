export type FixtureKind =
  | 'spot'
  | 'fresnel'
  | 'profile'
  | 'wash'
  | 'beam'
  | 'led';

export interface FixtureType {
  id: string;
  kind: FixtureKind;
  name: string;
  defaultColorTemp: number;
  defaultBeamAngle: number;
}

export interface Position {
  id: number;
  x: number;
  y: number;
}

export interface CueEntry {
  cueId: string;
  positionId: number;
  fixtureId: string;
  colorTemp: number;
  beamAngle: number;
}

export interface Cue {
  id: string;
  name: string;
  order: number;
  entries: CueEntry[];
}

export interface SceneData {
  positions: Position[];
  fixtures: FixtureType[];
  cues: Cue[];
}

export interface SceneScale {
  positions: number;
  cues: number;
  fixtures: number;
}
