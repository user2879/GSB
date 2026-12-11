// 本地监测记录的紧凑二进制格式（小端，版本 1）。
//
// 文件布局：
//   header            64 字节
//   station entries   stationCount * 32 字节
//   names blob        namesLength 字节（UTF-8，每条以 0x00 结尾）
//   records           recordCount * 28 字节
//   station index     recordCount * 4 字节（按 stationId,time,seq 排序的 record id）
//   time index        recordCount * 4 字节（按 time,seq,stationId 排序的 record id）
//
// record 28 字节：u32 id | u32 stationId | u32 time(秒) | u32 seq
//                 f32 stake(米) | f32 water(米) | f32 gate(米，NaN 表示缺失)

export const MAGIC = 0x444b4644; // 'DFKD'
export const VERSION = 1;
export const HEADER_SIZE = 64;
export const STATION_ENTRY_SIZE = 32;
export const RECORD_SIZE = 28;

export interface StationInfo {
  id: number;
  code: string;
  name: string;
  stakeMin: number;
  stakeMax: number;
  recordCount: number;
  timeMin: number;
  timeMax: number;
}

export interface Coverage {
  stationCount: number;
  recordCount: number;
  timeMin: number;
  timeMax: number;
  stations: StationInfo[];
}

export class DataFile {
  readonly buffer: ArrayBuffer;
  readonly version: number;
  readonly stationCount: number;
  readonly recordCount: number;
  readonly timeMin: number;
  readonly timeMax: number;
  private readonly namesOffset: number;
  private readonly recordsOffset: number;
  readonly stationIndexOffset: number;
  readonly timeIndexOffset: number;
  private readonly view: DataView;

  constructor(buffer: ArrayBuffer) {
    this.buffer = buffer;
    const view = new DataView(buffer);
    if (view.getUint32(0, true) !== MAGIC) {
      throw new Error('数据文件魔数不匹配，本地索引格式无法识别');
    }
    this.version = view.getUint32(4, true);
    if (this.version !== VERSION) {
      throw new Error(`不支持的本地索引版本：${this.version}`);
    }
    this.stationCount = view.getUint32(8, true);
    this.recordCount = view.getUint32(12, true);
    this.timeMin = view.getUint32(16, true);
    this.timeMax = view.getUint32(20, true);
    const namesLength = view.getUint32(24, true);
    this.namesOffset = HEADER_SIZE + this.stationCount * STATION_ENTRY_SIZE;
    this.recordsOffset = this.namesOffset + namesLength;
    this.stationIndexOffset = this.recordsOffset + this.recordCount * RECORD_SIZE;
    this.timeIndexOffset = this.stationIndexOffset + this.recordCount * 4;
    if (this.timeIndexOffset + this.recordCount * 4 > buffer.byteLength) {
      throw new Error('数据文件长度不足，索引段损坏');
    }
    this.view = view;
  }

  station(id: number): StationInfo {
    const off = HEADER_SIZE + id * STATION_ENTRY_SIZE;
    const v = this.view;
    const nameOff = v.getUint32(off + 8, true);
    const nameLen = v.getUint32(off + 12, true);
    const codeOff = v.getUint32(off + 16, true);
    const codeLen = v.getUint32(off + 20, true);
    const bytes = new Uint8Array(this.buffer);
    return {
      id: v.getUint32(off, true),
      name: new TextDecoder().decode(bytes.subarray(this.namesOffset + nameOff, this.namesOffset + nameOff + nameLen)),
      code: new TextDecoder().decode(bytes.subarray(this.namesOffset + codeOff, this.namesOffset + codeOff + codeLen)),
      stakeMin: v.getFloat32(off + 24, true),
      stakeMax: v.getFloat32(off + 28, true),
      recordCount: 0,
      timeMin: 0,
      timeMax: 0,
    };
  }

  stations(): StationInfo[] {
    const list: StationInfo[] = [];
    for (let i = 0; i < this.stationCount; i += 1) {
      list.push(this.station(i));
    }
    return list;
  }

  recordBase(id: number): number {
    return this.recordsOffset + id * RECORD_SIZE;
  }

  // 记录 24 字节：u32 id | u32 stationId | u32 time | u32 seq | f32 stake | f32 water | f32 gate
  recordStation(id: number): number {
    return this.view.getUint32(this.recordBase(id) + 4, true);
  }

  recordTime(id: number): number {
    return this.view.getUint32(this.recordBase(id) + 8, true);
  }

  recordSeq(id: number): number {
    return this.view.getUint32(this.recordBase(id) + 12, true);
  }

  recordStake(id: number): number {
    return this.view.getFloat32(this.recordBase(id) + 16, true);
  }

  recordWater(id: number): number {
    return this.view.getFloat32(this.recordBase(id) + 20, true);
  }

  recordGate(id: number): number {
    return this.view.getFloat32(this.recordBase(id) + 24, true);
  }

  stationIndexId(pos: number): number {
    return this.view.getUint32(this.stationIndexOffset + pos * 4, true);
  }

  timeIndexId(pos: number): number {
    return this.view.getUint32(this.timeIndexOffset + pos * 4, true);
  }

  coverage(stations: StationInfo[]): Coverage {
    return {
      stationCount: this.stationCount,
      recordCount: this.recordCount,
      timeMin: this.timeMin,
      timeMax: this.timeMax,
      stations,
    };
  }
}
