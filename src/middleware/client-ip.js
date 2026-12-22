import net from 'node:net';
import config from '../config.js';

/**
 * The visitor's address, from a header the hosting proxy sets.
 *
 * Behind Fly, `trust proxy` alone did not give each visitor their own
 * address: on 22 Dec 2026 a home broadband connection and a cloud container
 * were found sharing one rate-limit allowance, with identical reset times, so
 * `req.ip` was the same for everybody (a Fly proxy hop) and the whole site
 * shared one 600-request budget. Fly puts the address it accepted the
 * connection from in `Fly-Client-IP` and overwrites anything a client sends
 * under that name, so on Fly that header is the reliable answer.
 *
 * Off unless CLIENT_IP_HEADER is set (fly.toml sets `fly-client-ip`). Never
 * set it anywhere a client can reach the app without going through that
 * proxy: the header would then be whatever the client chose to send.
 *
 * Everything that reads `req.ip` -- rate limits, the login lockout key, the
 * contact-form IP hash, visit stats -- picks this up without changes.
 */
export function clientIp(req, res, next) {
  const header = config.clientIpHeader;
  if (header) {
    const value = String(req.get(header) || '').trim();
    if (net.isIP(value)) {
      Object.defineProperty(req, 'ip', { value, configurable: true, enumerable: true });
    }
  }
  next();
}
