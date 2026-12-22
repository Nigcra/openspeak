import { connect, type Socket } from "node:net";

import { nothing, type Command, type State } from "./keys.ts";

const retryMs = 2000;
const answerMs = 5000;
/** Longer than anything OpenSpeak sends. */
const longestLine = 64 * 1024;

export function pipePath(user = process.env["USERNAME"] ?? ""): string {
  return `\\\\.\\pipe\\OpenSpeak-control-${user}`;
}

/** Follows the OpenSpeak of this user, whether it runs already or is started later. */
export class OpenSpeak {
  state: State = nothing;
  readonly #path: string;
  readonly #changed: (state: State) => void;
  #socket: Socket | undefined;
  #retry: NodeJS.Timeout | undefined;
  #wanted = false;
  #text = "";
  #id = 0;
  readonly #waiting = new Map<number, (problem: string | undefined) => void>();

  constructor(path: string, changed: (state: State) => void) {
    this.#path = path;
    this.#changed = changed;
  }

  /** Looks for OpenSpeak from now on, or no longer when no key is on show. */
  follow(wanted: boolean): void {
    this.#wanted = wanted;
    if (wanted) {
      if (!this.#socket && !this.#retry) this.#connect();
    } else {
      clearTimeout(this.#retry);
      this.#retry = undefined;
      this.#socket?.destroy();
    }
  }

  /** Resolves to why it was not done, or to nothing if it was. */
  send(command: Command): Promise<string | undefined> {
    const socket = this.#socket;
    // What is sent while it connects goes out right after; in a multi action, both come at once.
    if (!socket) return Promise.resolve("not-running");
    const id = ++this.#id;
    return new Promise((resolve) => {
      const timer = setTimeout(() => this.#answered(id, "no-answer"), answerMs);
      this.#waiting.set(id, (problem) => {
        clearTimeout(timer);
        resolve(problem);
      });
      socket.write(JSON.stringify({ id, ...command }) + "\n");
    });
  }

  #connect(): void {
    this.#retry = undefined;
    this.#text = "";
    const socket = connect(this.#path);
    this.#socket = socket;
    socket.setEncoding("utf8");
    socket.on("data", (text: string) => this.#read(text));
    // "close" follows, also if nobody was there.
    socket.on("error", () => {});
    socket.on("close", () => {
      this.#socket = undefined;
      for (const id of [...this.#waiting.keys()]) this.#answered(id, "not-running");
      this.#show(nothing);
      if (this.#wanted) this.#retry = setTimeout(() => this.#connect(), retryMs);
    });
  }

  #read(text: string): void {
    const lines = (this.#text + text).split("\n");
    this.#text = lines.pop() ?? "";
    if (this.#text.length > longestLine) this.#socket?.destroy();
    for (const line of lines) {
      let message;
      try {
        message = JSON.parse(line);
      } catch {
        continue;
      }
      if (message?.event === "state") {
        this.#show({
          allowed: message.allowed === true,
          connected: message.connected === true,
          microphone: message.microphone === "on",
          sound: message.sound === "on",
          camera: message.camera === "on",
          share: message.share === "on",
          mayCamera: message.may?.camera === true,
          mayShare: message.may?.share === true,
        });
      } else if (message?.event === "done") {
        this.#answered(message.id, undefined);
      } else if (message?.event === "refused") {
        this.#answered(message.id, String(message.reason));
      }
    }
  }

  #answered(id: number, problem: string | undefined): void {
    const waiting = this.#waiting.get(id);
    this.#waiting.delete(id);
    waiting?.(problem);
  }

  #show(state: State): void {
    this.state = state;
    this.#changed(state);
  }
}
