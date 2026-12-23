import { useState } from 'react';
import { useForm } from '@tanstack/react-form';
import { useQueryClient } from '@tanstack/react-query';
import { api } from '../api/endpoints';
import { queryKeys, useCredentials, useDeleteCredentials, useSaveSettings, useSettings, useTestCredentials, useTestTelegram } from '../api/queries';
import type { Credentials } from '../api/types';
import { ErrorText } from '../components/ErrorText';
import { Modal } from '../components/Modal';
import { fmtKst } from '../lib/format';

const TOKEN_STATUS_LABEL: Record<Credentials['token']['status'], string> = {
  none: '없음',
  valid: '유효',
  expired: '만료',
};

function firstError(errors: readonly unknown[]): string | null {
  const e = errors.find(Boolean);
  return e === undefined ? null : String(e);
}

function CredentialsSection() {
  const qc = useQueryClient();
  const creds = useCredentials();
  const del = useDeleteCredentials();
  const test = useTestCredentials();
  const [confirmDelete, setConfirmDelete] = useState(false);
  const [saveError, setSaveError] = useState<unknown>(null);
  const [saved, setSaved] = useState(false);

  // Saved without useMutation so the secret is never retained in the mutation cache; after saving only the
  // masked values from the server are shown and the inputs are cleared.
  const form = useForm({
    defaultValues: { clientId: '', clientSecret: '' },
    onSubmit: async ({ value, formApi }) => {
      setSaveError(null);
      setSaved(false);
      try {
        const next = await api.saveCredentials({ clientId: value.clientId.trim(), clientSecret: value.clientSecret });
        qc.setQueryData(queryKeys.credentials, next);
        void qc.invalidateQueries({ queryKey: queryKeys.me });
        test.reset();
        setSaved(true);
      } catch (err) {
        setSaveError(err);
      } finally {
        formApi.reset();
      }
    },
  });

  const c = creds.data;

  return (
    <section className="panel">
      <div className="panel-title">토스증권 API 자격증명</div>
      <ErrorText error={creds.error} />
      {c && (
        <dl className="kv wide">
          <dt>상태</dt>
          <dd>{c.configured ? '등록됨' : '미등록'}</dd>
          <dt>Client ID</dt>
          <dd>{c.clientIdMasked ?? '—'}</dd>
          <dt>Client Secret</dt>
          <dd>{c.secretMasked ?? '—'}</dd>
          <dt>계좌(accountSeq)</dt>
          <dd>{c.accountSeq ?? '—'}</dd>
          <dt>토큰</dt>
          <dd>
            {TOKEN_STATUS_LABEL[c.token.status]}
            {c.token.expiresAt !== null && <span className="muted"> · 만료 {fmtKst(c.token.expiresAt)}</span>}
          </dd>
          <dt>수정 시각</dt>
          <dd>{fmtKst(c.updatedAt)}</dd>
        </dl>
      )}

      <form
        className="form"
        autoComplete="off"
        onSubmit={(e) => {
          e.preventDefault();
          void form.handleSubmit();
        }}
      >
        <form.Field name="clientId" validators={{ onChange: ({ value }) => (value.trim() ? undefined : 'Client ID를 입력하세요.') }}>
          {(field) => (
            <label className="field">
              <span>Client ID</span>
              <input
                autoComplete="off"
                spellCheck={false}
                value={field.state.value}
                onChange={(e) => field.handleChange(e.target.value)}
                onBlur={field.handleBlur}
              />
              {field.state.meta.isTouched && firstError(field.state.meta.errors) && (
                <em className="field-error">{firstError(field.state.meta.errors)}</em>
              )}
            </label>
          )}
        </form.Field>
        <form.Field name="clientSecret" validators={{ onChange: ({ value }) => (value ? undefined : 'Client Secret을 입력하세요.') }}>
          {(field) => (
            <label className="field">
              <span>Client Secret</span>
              <input
                type="password"
                autoComplete="new-password"
                spellCheck={false}
                value={field.state.value}
                onChange={(e) => field.handleChange(e.target.value)}
                onBlur={field.handleBlur}
              />
              {field.state.meta.isTouched && firstError(field.state.meta.errors) && (
                <em className="field-error">{firstError(field.state.meta.errors)}</em>
              )}
            </label>
          )}
        </form.Field>
        <div className="row">
          <form.Subscribe selector={(s) => [s.canSubmit, s.isSubmitting] as const}>
            {([canSubmit, isSubmitting]) => (
              <button type="submit" className="btn btn-primary" disabled={!canSubmit || isSubmitting}>
                {isSubmitting ? '저장 중…' : c?.configured ? '교체 저장' : '저장'}
              </button>
            )}
          </form.Subscribe>
          <button type="button" className="btn" disabled={!c?.configured || test.isPending} onClick={() => test.mutate()}>
            {test.isPending ? '테스트 중…' : '연결 테스트'}
          </button>
          <button type="button" className="btn btn-danger" disabled={!c?.configured || del.isPending} onClick={() => setConfirmDelete(true)}>
            삭제
          </button>
        </div>
      </form>

      {saved && <div className="ok-text">저장했습니다.</div>}
      <ErrorText error={saveError} />
      {test.data && (
        <div className="ok-text">
          연결 성공 · 계좌 {test.data.accountSeq} · 토큰 만료 {fmtKst(test.data.tokenExpiresAt)}
        </div>
      )}
      <ErrorText error={test.error} />
      <ErrorText error={del.error} />

      <Modal
        open={confirmDelete}
        title="자격증명 삭제"
        onClose={() => setConfirmDelete(false)}
        actions={
          <>
            <button type="button" className="btn" onClick={() => setConfirmDelete(false)}>
              취소
            </button>
            <button
              type="button"
              className="btn btn-danger"
              disabled={del.isPending}
              onClick={() =>
                del.mutate(undefined, {
                  onSuccess: () => {
                    test.reset();
                    setSaved(false);
                  },
                  onSettled: () => setConfirmDelete(false),
                })
              }
            >
              {del.isPending ? '삭제 중…' : '삭제'}
            </button>
          </>
        }
      >
        <p>저장된 Client ID·Secret과 토큰을 삭제합니다. 삭제하면 시세·주문·실시간 연결이 중단됩니다.</p>
      </Modal>
    </section>
  );
}

function TelegramForm({ initialChatId }: { initialChatId: string }) {
  const save = useSaveSettings();
  const test = useTestTelegram();
  const form = useForm({
    defaultValues: { chatId: initialChatId },
    onSubmit: ({ value }) => {
      const chatId = value.chatId.trim();
      save.mutate({ telegramChatId: chatId === '' ? null : chatId });
    },
  });

  return (
    <form
      className="form"
      onSubmit={(e) => {
        e.preventDefault();
        void form.handleSubmit();
      }}
    >
      <form.Field
        name="chatId"
        validators={{
          onChange: ({ value }) => {
            const v = value.trim();
            return v === '' || /^-?\d+$/.test(v) || /^@[A-Za-z0-9_]{5,}$/.test(v)
              ? undefined
              : 'chat ID는 숫자(그룹은 음수) 또는 @채널이름 형식입니다.';
          },
        }}
      >
        {(field) => (
          <label className="field">
            <span>Telegram chat ID (비우면 알림 끔)</span>
            <input
              autoComplete="off"
              spellCheck={false}
              value={field.state.value}
              onChange={(e) => field.handleChange(e.target.value)}
              onBlur={field.handleBlur}
            />
            {field.state.meta.isTouched && firstError(field.state.meta.errors) && (
              <em className="field-error">{firstError(field.state.meta.errors)}</em>
            )}
          </label>
        )}
      </form.Field>
      <div className="row">
        <form.Subscribe selector={(s) => s.canSubmit}>
          {(canSubmit) => (
            <button type="submit" className="btn btn-primary" disabled={!canSubmit || save.isPending}>
              {save.isPending ? '저장 중…' : '저장'}
            </button>
          )}
        </form.Subscribe>
        <button type="button" className="btn" disabled={test.isPending || !initialChatId} onClick={() => test.mutate()}>
          {test.isPending ? '보내는 중…' : '테스트 발송'}
        </button>
      </div>
      {save.isSuccess && <div className="ok-text">저장했습니다.</div>}
      <ErrorText error={save.error} />
      {test.isSuccess && <div className="ok-text">테스트 메시지를 보냈습니다.</div>}
      <ErrorText error={test.error} />
    </form>
  );
}

function PreferencesSection() {
  const settings = useSettings();
  const save = useSaveSettings();
  const s = settings.data;

  return (
    <>
      <section className="panel">
        <div className="panel-title">텔레그램 알림</div>
        <ErrorText error={settings.error} />
        {s && <TelegramForm key={s.telegramChatId ?? ''} initialChatId={s.telegramChatId ?? ''} />}
      </section>

      <section className="panel">
        <div className="panel-title">주문</div>
        {s && (
          <label className="check">
            <input
              type="checkbox"
              checked={save.isPending && save.variables.confirmOrders !== undefined ? save.variables.confirmOrders : s.confirmOrders}
              disabled={save.isPending}
              onChange={(e) => save.mutate({ confirmOrders: e.target.checked })}
            />
            주문 확인 창 표시
          </label>
        )}
        <ErrorText error={save.error} />
      </section>
    </>
  );
}

export function SettingsPage() {
  return (
    <div className="page settings">
      <CredentialsSection />
      <PreferencesSection />
      <section className="panel">
        <div className="panel-title">정보</div>
        <a href="/THIRD_PARTY_NOTICES.txt" target="_blank" rel="noreferrer">
          오픈소스 고지
        </a>
      </section>
    </div>
  );
}
