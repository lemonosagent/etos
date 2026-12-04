import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import test from "node:test";

import { bootDefault, connectRecovery, flashImage, MAX_IMAGE_SIZE, readImage, readSlotNames, renameSlot } from "../web-flash/recovery.mjs";

const encoder = new TextEncoder();
const decoder = new TextDecoder();
const recoveryStatus = "OK RECOVERY/1 running=bootmgr selected=ota_0 display=ok touch=ok littlefs=19398656 A=CONFIRMED B=EMPTY\n";
const flashComplete = "OK written and selected for trial boot\n";

function fakePort(respond) {
    let input;
    return {
        openings: 0,
        writes: [],
        async open() {
            this.openings += 1;
            this.readable = new ReadableStream({ start: (controller) => { input = controller; } });
            this.writable = new WritableStream({
                write: (bytes) => {
                    this.writes.push(bytes);
                    respond(this, bytes, (chunk) => input.enqueue(encoder.encode(chunk)), () => input.close());
                },
            });
        },
        async setSignals() {},
        async close() {
            assert.equal(this.readable.locked, false);
            assert.equal(this.writable.locked, false);
            this.readable = this.writable = null;
        },
    };
}

function fakeImage(size = 4113) {
    const bytes = new Uint8Array(size);
    const header = new DataView(bytes.buffer);
    header.setUint8(0, 0xe9);
    header.setUint16(12, 9, true);
    header.setUint32(32, 0xabcd5432, true);
    bytes.set(encoder.encode("test-version"), 48);
    bytes.set(encoder.encode("watch"), 80);
    return bytes;
}

test("checks the ESP32-S3 ETOS image header and slot size", async () => {
    const image = fakeImage();
    assert.deepEqual(await readImage(new Blob([image])), { bytes: image, version: "test-version" });
    await assert.rejects(readImage(new Blob([image.subarray(0, 128)])), /6 MiB/);
    await assert.rejects(readImage(new Blob([new Uint8Array(MAX_IMAGE_SIZE + 1)])), /6 MiB/);
    image[85] = 0x5f;
    await assert.rejects(readImage(new Blob([image])), /独立 ETOS/);
});

test("uses flash auto, SHA-256 and exact binary blocks before requesting trial boot", async () => {
    const bytes = fakeImage();
    const digest = createHash("sha256").update(bytes).digest("hex");
    const responses = [
        ["\nstatus\n", ["ESP-ROM: boot\r\n", recoveryStatus.slice(0, 20), `${recoveryStatus.slice(20)}SLOT A watch old\nEND\n`]],
        [`flash auto ${bytes.length} ${digest}\n`, ["READY ", "4096\n"]],
        [bytes.subarray(0, 4096), ["ACK\n"]],
        [bytes.subarray(4096), [flashComplete]],
        ["boot default\n", ["OK rebooting\n"]],
    ];
    const port = fakePort((_, sent, push) => {
        const [expected, chunks] = responses.shift();
        assert.deepEqual(sent, typeof expected === "string" ? encoder.encode(expected) : expected);
        chunks.forEach(push);
    });
    const { connection, status } = await connectRecovery(port, assert.fail);
    assert.equal(status.selected, "ota_0");
    assert.deepEqual(status.slots.A, { state: "CONFIRMED", version: "old" });
    assert.deepEqual(status.slots.B, { state: "EMPTY" });
    const progress = [];
    await flashImage(connection, bytes, (written, total) => progress.push([written, total]));
    assert.deepEqual(progress, [[0, 4113], [4096, 4113], [4113, 4113]]);
    await bootDefault(connection);
    assert.equal(responses.length, 0);
    await connection.close();
});

test("surfaces a verification failure without sending a restart command", async () => {
    const port = fakePort((_, sent, push) => {
        const command = decoder.decode(sent);
        if (command === "\nstatus\n") push(`${recoveryStatus}END\n`);
        else if (command.startsWith("flash auto ")) push("READY 4096\n");
        else push("ERR integrity check failed\n");
    });
    const { connection } = await connectRecovery(port, assert.fail);
    await assert.rejects(flashImage(connection, fakeImage(4096), () => {}), /integrity check failed/);
    assert.equal(port.writes.length, 3);
    await connection.close();
});

test("distinguishes equal versions by image ID and edits each name independently", async () => {
    const responses = new Map([
        ["\nstatus\n", `${recoveryStatus.replace("B=EMPTY", "B=CONFIRMED")}SLOT A watch same\nSLOT B watch same\nEND\n`],
        ["names\n", "OK NAMES\nSLOT A IMAGE=11111111 NAME=Stable\nSLOT B IMAGE=22222222 NAME=\nEND\n"],
        ["rename B Jump test\n", "OK name saved\n"],
        ["rename A\n", "OK name saved\n"],
    ]);
    const port = fakePort((_, sent, push) => {
        const response = responses.get(decoder.decode(sent));
        assert.ok(response);
        push(response);
    });
    const { connection, status } = await connectRecovery(port, assert.fail);
    assert.equal(status.slots.A.version, status.slots.B.version);
    assert.deepEqual(await readSlotNames(connection), {
        A: { imageId: "11111111", name: "Stable" }, B: { imageId: "22222222", name: "" },
    });
    assert.equal(await renameSlot(connection, "B", " Jump test "), "Jump test");
    assert.equal(await renameSlot(connection, "A", ""), "");
    await assert.rejects(renameSlot(connection, "A", "invalid\nboot A"), /24 个字符/);
    assert.equal(port.writes.length, 4);
    await connection.close();
});

test("keeps recovery status usable with firmware that has no image names", async () => {
    const port = fakePort((_, sent, push) => {
        if (decoder.decode(sent) === "names\n") push("ERR expected status, health, boot, once, flash or backup\n");
        else push(`${recoveryStatus}END\n`);
    });
    const { connection, status } = await connectRecovery(port, assert.fail);
    assert.equal(status.selected, "ota_0");
    assert.deepEqual(await readSlotNames(connection), {});
    await connection.close();
});

test("stops sending blocks when the USB connection disconnects during transfer", async () => {
    const port = fakePort((_, sent, push, disconnect) => {
        const command = decoder.decode(sent);
        if (command === "\nstatus\n") push(`${recoveryStatus}END\n`);
        else if (command.startsWith("flash auto ")) push("READY 4096\n");
        else disconnect();
    });
    const { connection } = await connectRecovery(port, assert.fail);
    await assert.rejects(flashImage(connection, fakeImage(), () => {}), /串口已断开/);
    assert.equal(port.writes.length, 3);
    await connection.close();
});

test("restarts a running ETOS through Brookesia and reopens the same port", async () => {
    const operations = [];
    const port = fakePort((device, sent, push) => {
        const text = decoder.decode(sent);
        if (text === "\nstatus\n") {
            if (device.openings > 1) push(`${recoveryStatus}END\n`);
            return;
        }
        const request = JSON.parse(text);
        operations.push(request.op);
        assert.equal(request.version, 1);
        if (request.op === "hello") {
            push(`${JSON.stringify({
                op: "hello", request_id: request.request_id, ok: true,
                protocol_version: 1, transport: "serial_jtag", session: "exclusive",
            })}\n`);
        } else if (request.op === "call") {
            assert.equal(request.service, "WatchSystem");
            assert.equal(request.function, "RestartToRecovery");
            assert.deepEqual(request.args, {});
            push(`${JSON.stringify({ op: "call", request_id: request.request_id, ok: true })}\n`);
        }
    });
    let restarting = false;
    const { connection, status } = await connectRecovery(port, () => { restarting = true; });
    assert.equal(status.running, "bootmgr");
    assert.equal(restarting, true);
    assert.equal(port.openings, 2);
    assert.deepEqual(operations, ["hello", "call", "goodbye"]);
    await connection.close();
});
