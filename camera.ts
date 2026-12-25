import { parseJson, service } from "ziran";

export const request: (message: string) => string | undefined = service("camera");

export type Facing = "back" | "front";

export type Picture = { __ziranImage: number; mime: string };

export interface Status {
  state: string;
  reason: string;
  frame: number;
  width: number;
  height: number;
  /** Clockwise quarter-turn from raw luma to the upright preview. */
  rotation: number;
  preview: Picture | undefined;
  luma: Picture | undefined;
}

function picture(value: unknown, mime: string): Picture | undefined {
  return typeof value === "number" && value > 0
    ? { __ziranImage: value, mime: mime }
    : undefined;
}

function status(message: Record<string, unknown>): Status {
  const reply = request(JSON.stringify(message));
  const parsed = reply === undefined ? undefined : parseJson(reply);
  const value: Record<string, unknown> =
    parsed !== undefined &&
    parsed.ok &&
    parsed.value !== null &&
    typeof parsed.value === "object"
      ? (parsed.value as Record<string, unknown>)
      : { state: "unavailable" };
  return {
    state: typeof value.state === "string" ? value.state : "unavailable",
    reason: typeof value.reason === "string" ? value.reason : "",
    frame: typeof value.frame === "number" ? value.frame : 0,
    width: typeof value.width === "number" ? value.width : 0,
    height: typeof value.height === "number" ? value.height : 0,
    rotation:
      value.rotation === 90 || value.rotation === 180 || value.rotation === 270
        ? value.rotation
        : 0,
    preview: picture(value.preview, "image/jpeg"),
    luma: picture(value.luma, "image/x-ziran-gray")
  };
}

export function open(facing: Facing, liveView = false): Status {
  return status({ op: "open", facing: facing, liveView });
}

export function poll(): Status {
  return status({ op: "poll" });
}

export function close(): Status {
  return status({ op: "close" });
}

export function openSettings(): Status {
  return status({ op: "settings" });
}
