import { httpBasic, localDev } from "eve/channels/auth";
import { eveChannel } from "eve/channels/eve";

export default eveChannel({
  auth: process.env.EVE_LOCAL_PASSWORD
    ? [httpBasic({ username: "eve", password: process.env.EVE_LOCAL_PASSWORD })]
    : [localDev()],
});
