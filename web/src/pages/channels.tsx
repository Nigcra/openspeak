import { type Channel, type Me, call, useData } from "../api";
import { t } from "../i18n";
import { Dialog, ErrorNote, Loaded, NameField, Page, textOf, useAction, useDialog } from "../ui";

export function Channels({ me }: { me: Me }) {
  const channels = useData<Channel[]>("/channels");
  const { open, show, close } = useDialog();
  const { busy, error, run } = useAction();
  const mayManage = me.permissions.includes("manage_channels");
  const mayRule = me.permissions.includes("manage_permissions");
  const { reload } = channels;

  const edit = (channel?: Channel) =>
    show(
      <Dialog
        title={channel ? t("Rename {name}", { name: channel.name }) : t("New channel")}
        action={channel ? t("Rename") : t("Create")}
        onClose={close}
        onSubmit={async (form) => {
          const body = { name: textOf(form, "name").trim() };
          await (channel
            ? call("PATCH", `/channels/${channel.id}`, body)
            : call("POST", "/channels", body));
          reload();
        }}
      >
        <NameField value={channel?.name} />
      </Dialog>,
    );

  const setInherit = async (channel: Channel, inherit: boolean) => {
    await call("PATCH", `/channels/${channel.id}`, { inherit });
    reload();
  };

  const makePrivate = (channel: Channel) =>
    show(
      <Dialog
        title={t("Make {name} private?", { name: channel.name })}
        action={t("Make private")}
        onClose={close}
        onSubmit={() => setInherit(channel, false)}
      >
        <p>
          {t("Afterwards only people with a permission for this channel can join, not even admins. Set it up under Permissions.")}
        </p>
      </Dialog>,
    );

  const remove = (channel: Channel) =>
    show(
      <Dialog
        title={t("Delete the channel {name}?", { name: channel.name })}
        action={t("Delete")}
        danger
        onClose={close}
        onSubmit={async () => {
          await call("DELETE", `/channels/${channel.id}`);
          reload();
        }}
      >
        <p>{t("People in it are moved to the first channel. Its permissions are lost.")}</p>
      </Dialog>,
    );

  return (
    <Page
      title={t("Channels")}
      action={
        mayManage && (
          <button className="primary" onClick={() => edit()}>
            {t("New channel")}
          </button>
        )
      }
    >
      {open}
      <ErrorNote>{error}</ErrorNote>
      <Loaded from={channels}>
        {(channels) => (
          <div className="scroll">
            <table>
              <thead>
                <tr>
                  <th>{t("Name")}</th>
                  <th>{t("Access")}</th>
                  <th>{t("Actions")}</th>
                </tr>
              </thead>
              <tbody>
                {channels.map((channel, index) => (
                  <tr key={channel.id}>
                    <th scope="row">
                      {channel.name}
                      {index === 0 && <span className="tag">{t("Users arrive here")}</span>}
                    </th>
                    <td>
                      {channel.inherit
                        ? t("Server-wide permissions apply")
                        : t("Private: only its own permissions apply")}
                    </td>
                    <td className="actions">
                      {mayRule && (
                        <>
                          <a className="button" href="#permissions"
                            onClick={() => sessionStorage.setItem("place", String(channel.id))}>
                            {t("Permissions")}
                          </a>
                          {channel.inherit ? (
                            <button onClick={() => makePrivate(channel)}>{t("Make private")}</button>
                          ) : (
                            <button disabled={busy}
                              onClick={() => void run(() => setInherit(channel, true))}>
                              {t("Make public")}
                            </button>
                          )}
                        </>
                      )}
                      {mayManage && (
                        <>
                          <button onClick={() => edit(channel)}>{t("Rename")}</button>
                          {index > 0 && (
                            <button onClick={() => remove(channel)}>{t("Delete")}</button>
                          )}
                        </>
                      )}
                    </td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>
        )}
      </Loaded>
    </Page>
  );
}
