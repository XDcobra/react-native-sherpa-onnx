/**
 * Minimal CSV reader for the model licence files.
 *
 * Columns are matched by header name, so files may carry extra columns, lack
 * trailing columns, or list columns in another order. Double-quoted fields
 * (with `""` escapes) are supported. A row with more fields than the header
 * keeps the surplus in the last column (unquoted URLs may contain commas).
 */
export function parseCsvRecords(csv: string): Record<string, string>[] {
  const text = csv.charCodeAt(0) === 0xfeff ? csv.slice(1) : csv;
  const rows = splitRows(text);
  const headerRow = rows.shift();
  if (!headerRow) return [];
  const headers = headerRow.map((h) => h.trim());
  const records: Record<string, string>[] = [];
  for (const row of rows) {
    if (row.length === 1 && row[0]!.trim() === '') continue;
    const fields =
      row.length > headers.length
        ? [
            ...row.slice(0, headers.length - 1),
            row.slice(headers.length - 1).join(','),
          ]
        : row;
    const record: Record<string, string> = {};
    headers.forEach((header, i) => {
      if (header) record[header] = (fields[i] ?? '').trim();
    });
    records.push(record);
  }
  return records;
}

function splitRows(text: string): string[][] {
  const rows: string[][] = [];
  let row: string[] = [];
  let field = '';
  let quoted = false;
  for (let i = 0; i < text.length; i++) {
    const c = text[i]!;
    if (quoted) {
      if (c === '"') {
        if (text[i + 1] === '"') {
          field += '"';
          i++;
        } else {
          quoted = false;
        }
      } else {
        field += c;
      }
    } else if (c === '"' && field === '') {
      quoted = true;
    } else if (c === ',') {
      row.push(field);
      field = '';
    } else if (c === '\n' || c === '\r') {
      if (c === '\r' && text[i + 1] === '\n') i++;
      row.push(field);
      rows.push(row);
      row = [];
      field = '';
    } else {
      field += c;
    }
  }
  if (field !== '' || row.length > 0) {
    row.push(field);
    rows.push(row);
  }
  return rows;
}
