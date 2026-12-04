/** Fields of a lexicon file name `lexicon-<id>.txt`. */
export type LexiconFileInfo = {
  /** Raw id between `lexicon-` and `.txt`, for example `en-us`, `vi`, `zh-g2pw`. */
  languageId: string;
  /** Language subtag (`en`, `vi`) when the id is a language or language-region pair. */
  language?: string;
  /** Upper-case region subtag (`US`) when the id is a language-region pair. */
  region?: string;
};

/**
 * Parses `lexicon-<id>.txt`. Returns null for any other name (including `lexicon.txt`
 * and names with a path). `language` and `region` are set only when the whole id is a
 * language (`vi`) or a language-region pair (`en-us`, `en_GB`); any other id
 * (`zh-g2pw`) keeps just the raw `languageId`.
 */
export function parseLexiconFileName(fileName: string): LexiconFileInfo | null {
  const match = /^lexicon-([^/\\]+)\.txt$/i.exec(fileName);
  if (!match) return null;
  const languageId = match[1]!.toLowerCase();
  const parts = /^([a-z]{2,3})(?:[-_]([a-z]{2}))?$/.exec(languageId);
  if (!parts) return { languageId };
  return {
    languageId,
    language: parts[1]!,
    ...(parts[2] ? { region: parts[2].toUpperCase() } : {}),
  };
}
