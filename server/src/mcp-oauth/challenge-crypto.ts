import {
  createCipheriv, createDecipheriv, createPublicKey, diffieHellman, generateKeyPairSync,
  hkdfSync, randomBytes, type KeyObject,
} from "node:crypto";

const ALGORITHM = "ECDH-P256-HKDF-SHA256-AES256GCM";

export interface McpRefreshChallenge {
  challenge_id: string;
  algorithm: typeof ALGORITHM;
  device_id: string;
  ephemeral_public_key: string;
  iv: string;
  ciphertext: string;
  auth_tag: string;
}

function readPublicKey(encoded: string): KeyObject {
  const key = createPublicKey({ key: Buffer.from(encoded, "base64url"), format: "der", type: "spki" });
  if (key.asymmetricKeyType !== "ec" || key.asymmetricKeyDetails?.namedCurve !== "prime256v1") {
    throw new Error("Expected a P-256 public key");
  }
  return key;
}

function deriveKey(privateKey: KeyObject, publicKey: KeyObject, challengeId: string, deviceId: string): Buffer {
  const secret = diffieHellman({ privateKey, publicKey });
  return Buffer.from(hkdfSync("sha256", secret, challengeId, "cernere-mcp-refresh-challenge:" + deviceId, 32));
}

function aad(challengeId: string, deviceId: string, clientId: string): Buffer {
  return Buffer.from([challengeId, deviceId, clientId].join(":"), "utf8");
}

export function encryptMcpRefreshChallenge(
  plaintext: string, challengeId: string, deviceId: string, clientId: string, devicePublicKey: string,
): McpRefreshChallenge {
  const ephemeral = generateKeyPairSync("ec", { namedCurve: "prime256v1" });
  const key = deriveKey(ephemeral.privateKey, readPublicKey(devicePublicKey), challengeId, deviceId);
  const iv = randomBytes(12);
  const cipher = createCipheriv("aes-256-gcm", key, iv, { authTagLength: 16 });
  cipher.setAAD(aad(challengeId, deviceId, clientId));
  const encrypted = Buffer.concat([cipher.update(plaintext, "utf8"), cipher.final()]);
  return {
    challenge_id: challengeId,
    algorithm: ALGORITHM,
    device_id: deviceId,
    ephemeral_public_key: ephemeral.publicKey.export({ format: "der", type: "spki" }).toString("base64url"),
    iv: iv.toString("base64url"),
    ciphertext: encrypted.toString("base64url"),
    auth_tag: cipher.getAuthTag().toString("base64url"),
  };
}

export function decryptMcpRefreshChallenge(challenge: McpRefreshChallenge, clientId: string, devicePrivateKey: KeyObject): string {
  if (challenge.algorithm !== ALGORITHM) throw new Error("Unsupported MCP challenge algorithm");
  const { challenge_id: challengeId, device_id: deviceId } = challenge;
  const key = deriveKey(devicePrivateKey, readPublicKey(challenge.ephemeral_public_key), challengeId, deviceId);
  const iv = Buffer.from(challenge.iv, "base64url");
  if (iv.length !== 12) throw new Error("Invalid MCP challenge IV");
  const decipher = createDecipheriv("aes-256-gcm", key, iv, { authTagLength: 16 });
  decipher.setAAD(aad(challengeId, deviceId, clientId));
  decipher.setAuthTag(Buffer.from(challenge.auth_tag, "base64url"));
  return Buffer.concat([decipher.update(Buffer.from(challenge.ciphertext, "base64url")), decipher.final()]).toString("utf8");
}
