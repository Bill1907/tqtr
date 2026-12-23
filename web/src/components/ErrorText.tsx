import { errorMessage } from '../api/client';

/** Server error messages are already user-facing Korean; show them verbatim. */
export function ErrorText({ error }: { error: unknown }) {
  if (!error) return null;
  return <div className="error-text">{errorMessage(error)}</div>;
}
