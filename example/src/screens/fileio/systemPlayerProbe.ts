import { NativeModules } from 'react-native';

/** S4: what the system player makes of an exported file (example-app native module `PlayerProbe`). */

type AndroidTrack = {
  index: number;
  type: string;
  language: string;
  mime: string;
  selectable?: boolean;
  selectError?: string;
};

type IosTrack = {
  id: number;
  mediaType: string;
  subtype: string;
  language: string;
  enabled: boolean;
};

type IosOption = {
  displayName: string;
  language: string;
  mediaType: string;
  selectable: boolean;
};

type ProbeResult = {
  player: string;
  extractorTracks?: { index: number; mime: string; language?: string }[];
  playerTracks?: AndroidTrack[];
  playable?: boolean;
  tracks?: IosTrack[];
  legibleOptions?: IosOption[];
};

type PlayerProbeModule = {
  describeTracks(path: string): Promise<ProbeResult>;
};

/** Pure: turns the native result into readout lines (covered by a jest test). */
export function formatSystemPlayerReport(result: ProbeResult): string[] {
  const lines = [`system player: ${result.player}`];
  if (result.playerTracks) {
    for (const t of result.playerTracks) {
      const text = t.type === 'timedtext' || t.type === 'subtitle';
      lines.push(
        `player track ${t.index}: ${t.type} ${t.mime}${
          t.language ? ` [${t.language}]` : ''
        }${
          text
            ? t.selectable
              ? ' (selectable)'
              : ` (not selectable${t.selectError ? `: ${t.selectError}` : ''})`
            : ''
        }`
      );
    }
    const subs = result.playerTracks.filter(
      (t) => t.type === 'timedtext' || t.type === 'subtitle'
    );
    lines.push(
      `subtitle tracks shown: ${subs.length}, selectable: ${
        subs.filter((t) => t.selectable).length
      }`
    );
  }
  if (result.extractorTracks) {
    lines.push(
      `extractor tracks: ${result.extractorTracks
        .map((t) => t.mime)
        .join(', ')}`
    );
  }
  if (result.tracks) {
    lines.push(`playable: ${result.playable ? 'yes' : 'no'}`);
    for (const t of result.tracks) {
      lines.push(
        `asset track ${t.id}: ${t.mediaType}${
          t.subtype ? ` ${t.subtype}` : ''
        }${t.language ? ` [${t.language}]` : ''}`
      );
    }
  }
  if (result.legibleOptions) {
    for (const o of result.legibleOptions) {
      lines.push(
        `legible option: ${o.displayName}${
          o.language ? ` [${o.language}]` : ''
        } (${o.selectable ? 'selectable' : 'not selectable'})`
      );
    }
    lines.push(
      `subtitle tracks shown: ${result.legibleOptions.length}, selectable: ${
        result.legibleOptions.filter((o) => o.selectable).length
      }`
    );
  }
  return lines;
}

export async function describeSystemPlayer(path: string): Promise<string[]> {
  const module = NativeModules.PlayerProbe as PlayerProbeModule | undefined;
  if (!module) return ['system player: PlayerProbe module not linked'];
  return formatSystemPlayerReport(await module.describeTracks(path));
}
