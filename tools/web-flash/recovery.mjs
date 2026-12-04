export const BLOCK_SIZE = 4096;
export const MAX_IMAGE_SIZE = 6 * 1024 * 1024;
export const SERIAL_JTAG = { usbVendorId: 0x303a, usbProductId: 0x1001 };

const encoder = new TextEncoder();
const decoder = new TextDecoder();
const statusFormat = /^OK RECOVERY\/1 running=(\S+) selected=(\S+) display=\S+ touch=\S+ littlefs=\d+ A=(.+) B=(.+)$/;
const flashComplete = "OK written and selected for trial boot";

class SerialTimeout extends Error {}

async function withTimeout(promise, milliseconds) {
    let timer;
    try {
        return await Promise.race([promise, new Promise((_, reject) => {
            timer = setTimeout(() => reject(new SerialTimeout("等待手表响应超时。")), milliseconds);
        })]);
    } finally {
        clearTimeout(timer);
    }
}

class SerialConnection {
    static async open(port) {
        await port.open({ baudRate: 115200 });
        try {
            // Release RTS first to avoid triggering the ESP32-S3 reset sequence.
            await port.setSignals({ requestToSend: false });
            await port.setSignals({ dataTerminalReady: false });
            return new SerialConnection(port);
        } catch (error) {
            await port.close().catch(() => {});
            throw error;
        }
    }

    constructor(port) {
        this.port = port;
        this.writer = port.writable.getWriter();
        this.reader = port.readable.getReader();
        this.decoder = new TextDecoder();
        this.buffer = "";
        this.pendingRead = undefined;
    }

    async write(data) {
        const bytes = typeof data === "string" ? encoder.encode(data) : data;
        await withTimeout(this.writer.write(bytes), 5000);
    }

    async line(deadline) {
        while (performance.now() < deadline) {
            const end = this.buffer.indexOf("\n");
            if (end !== -1) {
                const line = this.buffer.slice(0, end);
                this.buffer = this.buffer.slice(end + 1);
                return line.trim();
            }
            if (this.buffer.length > 65536) {
                throw new Error("串口响应过长。");
            }
            // Keep the pending stream read if a probe times out on this connection.
            this.pendingRead ??= this.reader.read();
            const { done, value } = await withTimeout(this.pendingRead, deadline - performance.now());
            this.pendingRead = undefined;
            if (done) {
                throw new Error("手表串口已断开。");
            }
            this.buffer += this.decoder.decode(value, { stream: true });
        }
        throw new SerialTimeout("等待手表响应超时。");
    }

    async close() {
        await this.reader.cancel().catch(() => {});
        this.reader.releaseLock();
        this.writer.releaseLock();
        await this.port.close().catch(() => {});
    }
}

function checkReply(line) {
    if (line.startsWith("ERR ")) {
        throw new Error(line.slice(4));
    }
}

async function readStatus(connection, timeout) {
    await connection.write("\nstatus\n");
    const deadline = performance.now() + timeout;
    let header;
    while (!header) {
        header = statusFormat.exec(await connection.line(deadline));
    }
    const [, running, selected, a, b] = header;
    const slots = { A: { state: a }, B: { state: b } };
    for (let index = 0; index <= 2; index += 1) {
        const line = await connection.line(deadline);
        if (line === "END") {
            return { running, selected, slots };
        }
        const slot = /^SLOT ([AB]) \S+ (.+)$/.exec(line);
        if (!slot || index === 2) {
            throw new Error("无法读取救援固件的槽位状态。");
        }
        slots[slot[1]].version = slot[2];
    }
}

async function waitForReply(connection, expected, timeout = 15000) {
    const deadline = performance.now() + timeout;
    while (true) {
        const line = await connection.line(deadline);
        checkReply(line);
        if (line === expected) {
            return;
        }
        if (/^(?:OK |READY |ACK\b)/.test(line)) {
            throw new Error(`收到意外的救援固件响应 ${line}`);
        }
    }
}

export async function readSlotNames(connection) {
    await connection.write("names\n");
    const deadline = performance.now() + 3500;
    while (true) {
        const line = await connection.line(deadline);
        if (line.startsWith("ERR expected ")) return {};
        checkReply(line);
        if (line === "OK NAMES") break;
    }
    const names = {};
    for (let index = 0; index <= 2; index += 1) {
        const line = await connection.line(deadline);
        if (line === "END") return names;
        const slot = /^SLOT ([AB]) IMAGE=([0-9A-F]{8}) NAME=([A-Za-z0-9 ._-]{0,24})$/.exec(line);
        if (!slot || index === 2 || Object.hasOwn(names, slot[1])) {
            throw new Error("无法读取救援固件的镜像名称。");
        }
        names[slot[1]] = { imageId: slot[2], name: slot[3] };
    }
}

export async function renameSlot(connection, slot, input) {
    const name = input.trim();
    if (slot !== "A" && slot !== "B") throw new Error("请选择 A 或 B 槽。");
    if (!/^[A-Za-z0-9 ._-]{0,24}$/.test(name)) {
        throw new Error("名称最多 24 个字符，可用英文字母、数字、空格、点、短横线和下划线。");
    }
    await connection.write(`rename ${slot}${name ? ` ${name}` : ""}\n`);
    await waitForReply(connection, "OK name saved");
    return name;
}

async function requestRecoveryRestart(connection) {
    // Brookesia control messages are JSON lines keyed by request_id.
    const requestId = crypto.getRandomValues(new Uint32Array(1))[0] % 0x7ffffffe + 1;
    const send = (op, id, fields) => connection.write(`${JSON.stringify({
        version: 1, op, request_id: id, ...fields,
    })}\n`);
    const waitFor = async (id, operation) => {
        const deadline = performance.now() + 3500;
        while (true) {
            const line = await connection.line(deadline);
            if (!line.startsWith("{")) {
                continue;
            }
            let reply;
            try {
                reply = JSON.parse(line);
            } catch {
                continue;
            }
            if (reply.request_id === id && (reply.op === operation || reply.op === "error")) {
                if (reply.ok === false || reply.op === "error") {
                    throw new Error(reply.error || reply.error_code || "手表拒绝了 USB 请求。");
                }
                return reply;
            }
        }
    };

    await send("hello", requestId);
    const hello = await waitFor(requestId, "hello");
    try {
        if (hello.protocol_version !== 1 || hello.session !== "exclusive" || hello.transport !== "serial_jtag") {
            throw new Error("手表的 USB 控制协议不兼容。");
        }
        await send("call", requestId + 1, { service: "WatchSystem", function: "RestartToRecovery", args: {} });
        await waitFor(requestId + 1, "call");
    } finally {
        await send("goodbye", requestId + 2).catch(() => {});
    }
}

const delay = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

export async function connectRecovery(port, restarting) {
    let connection = await SerialConnection.open(port);
    try {
        try {
            return { connection, status: await readStatus(connection, 1200) };
        } catch (error) {
            if (!(error instanceof SerialTimeout)) {
                throw error;
            }
        }
        restarting();
        try {
            await requestRecoveryRestart(connection);
        } catch (error) {
            throw new Error(`无法请求进入救援模式。请重启手表并按住屏幕中央，再连接。${error instanceof SerialTimeout ? "" : `（${error.message}）`}`);
        }
    } catch (error) {
        await connection.close();
        throw error;
    }
    await connection.close();

    const deadline = performance.now() + 11000;
    // Reopen only the approved port, never another device with the same USB IDs.
    await delay(900);
    while (performance.now() < deadline) {
        connection = undefined;
        try {
            connection = await SerialConnection.open(port);
            return { connection, status: await readStatus(connection, 1600) };
        } catch {
            await connection?.close();
            await delay(400);
        }
    }
    throw new Error("手表已收到重启请求。请等救援画面出现后，重新选择手表的 USB 串口。");
}

export async function readImage(file) {
    if (file.size < BLOCK_SIZE || file.size > MAX_IMAGE_SIZE) {
        throw new Error("请选择大小不超过 6 MiB 的 ETOS watch.bin。");
    }
    const bytes = new Uint8Array(await file.arrayBuffer());
    const header = new DataView(bytes.buffer);
    // ESP-IDF image header (24 bytes), segment header (8 bytes), then app description.
    const description = 32;
    const readString = (offset) => decoder.decode(bytes.subarray(offset, offset + 32)).split("\0", 1)[0];
    if (header.getUint8(0) !== 0xe9 || header.getUint16(12, true) !== 9 ||
        header.getUint32(description, true) !== 0xabcd5432 || readString(description + 48) !== "watch") {
        throw new Error("请选择为 ESP32-S3 构建的独立 ETOS watch.bin。");
    }
    return { bytes, version: readString(description + 16) };
}

export async function flashImage(connection, bytes, onProgress) {
    const digestBytes = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
    const digest = Array.from(digestBytes, (byte) => byte.toString(16).padStart(2, "0")).join("");
    await connection.write(`flash auto ${bytes.length} ${digest}\n`);
    await waitForReply(connection, "READY 4096");
    onProgress(0, bytes.length);
    for (let offset = 0; offset < bytes.length; offset += BLOCK_SIZE) {
        const block = bytes.subarray(offset, offset + BLOCK_SIZE);
        const written = offset + block.length;
        await connection.write(block);
        if (written < bytes.length) {
            await waitForReply(connection, "ACK");
        }
        onProgress(written, bytes.length);
    }
    await waitForReply(connection, flashComplete, 30000);
}

export async function bootDefault(connection) {
    await connection.write("boot default\n");
    await waitForReply(connection, "OK rebooting");
}
