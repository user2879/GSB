import type { Transcription } from '../data/transcriptions';

export type ParagraphView = 'paragraphs' | 'continuous';

interface Props {
  transcription: Transcription | null;
  language: string;
  view: ParagraphView;
}

export function TranscriptionPane({ transcription, language, view }: Props) {
  return (
    <div className="text-pane" data-lang={language} data-testid="text-pane" dir="rtl" lang={language}>
      {transcription === null ? (
        <div className="loading-note">…</div>
      ) : view === 'paragraphs' ? (
        <div className="para-list" key={transcription.pageId + ':' + language}>
          {transcription.paragraphs.map((p) => (
            <p className="para" data-n={p.n} key={p.n}>
              <span className="pnum">{p.n}</span>
              <span className="ptext">{p.text}</span>
            </p>
          ))}
        </div>
      ) : (
        <div className="continuous" key={transcription.pageId + ':' + language}>
          {transcription.paragraphs.map((p) => (
            <span className="cpara" data-n={p.n} key={p.n}>
              <span className="pnum">{p.n}</span>
              <span className="ptext">{p.text}</span>{' '}
            </span>
          ))}
        </div>
      )}
    </div>
  );
}
