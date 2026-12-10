export type DotCellType = 6 | 8;

export type DeclSource =
  | 'rowcol-mark'
  | 'span-decl'
  | 'merge-decl'
  | 'proof-pass'
  | 'legacy-import';

export type DeclKind = 'place' | 'merge' | 'span';

export interface DotBlock {
  unitId: string;
  cellType: DotCellType;
  dots: number[];
  glyphId: string;
  glyphPath: string;
  origin: string;
  label?: string;
}

export interface CellDeclaration {
  declId: string;
  kind: DeclKind;
  row: number;
  col: number;
  rowspan?: number;
  colspan?: number;
  unitId?: string;
  textId?: string;
  annotationIds?: string[];
  source: DeclSource;
  seq: number;
  note?: string;
}

export interface TextEntry {
  textId: string;
  braille: string;
  transcription: string;
  unitId?: string;
  source?: string;
}

export interface AnnotationTarget {
  row?: number;
  col?: number;
  unitId?: string;
  declId?: string;
}

export interface Annotation {
  annotationId: string;
  code: string;
  summary: string;
  detail?: string;
  target: AnnotationTarget;
  source?: string;
}

export interface ManuscriptNote {
  noteId: string;
  category: string;
  text: string;
}

export interface BrailleManuscript {
  schema: 'gsb-braille-proof/v1';
  docId: string;
  title: string;
  pressNo?: string;
  grid: { rows: number; cols: number };
  dotBlocks: DotBlock[];
  declarations: CellDeclaration[];
  textFlow: TextEntry[];
  annotations: Annotation[];
  notes?: ManuscriptNote[];
}

export interface WhitelistGlyphEntry {
  id: string;
  path: string;
  cellType: DotCellType;
  mask: number;
  sha256: string;
  bytes: number;
}

export interface WhitelistManuscriptEntry {
  docId: string;
  path: string;
  bytes: number;
  sha256: string;
}

export interface ResourceWhitelist {
  schema: 'gsb-public-whitelist/v1';
  issuedBy: string;
  bootstrapPaths: string[];
  exactPaths: string[];
  prefixes: string[];
  glyphs: WhitelistGlyphEntry[];
  manuscripts: WhitelistManuscriptEntry[];
}

export interface PlacementAssignment {
  unitId: string;
  row: number;
  col: number;
  cellKey: string;
  declId: string;
  source: DeclSource;
}

export interface ResolvedCell {
  key: string;
  row: number;
  col: number;
  rowSpan: number;
  colSpan: number;
  covers: string[];
  hasDeclaration: boolean;
  winner: CellDeclaration | null;
  groupDecls: CellDeclaration[];
  conflicts: CellDeclaration[];
  repeats: CellDeclaration[];
  unit: DotBlock | null;
  text: TextEntry | null;
  annotations: Annotation[];
  empty: boolean;
}

export interface ResolutionWarning {
  code: string;
  message: string;
  declId?: string;
  cellKey?: string;
}

export interface ResolvedManuscript {
  docId: string;
  title: string;
  rows: number;
  cols: number;
  cells: ResolvedCell[];
  cellByKey: Record<string, ResolvedCell>;
  coordinateOwner: Record<string, string>;
  assignments: PlacementAssignment[];
  unitAdoption: Record<string, string>;
  annotationCell: Record<string, string>;
  unboundAnnotations: string[];
  warnings: ResolutionWarning[];
  stats: {
    unitCount: number;
    declarationCount: number;
    cellCount: number;
    declaredCellCount: number;
    emptyCellCount: number;
    mergedCellCount: number;
    conflictCellCount: number;
    conflictDeclarationCount: number;
    repeatDeclarationCount: number;
    annotationCount: number;
    orphanAnnotationCount: number;
  };
}
