import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

// Chrome and Edge on Windows test for a blank account password whenever a profile has no cached answer.
// Windows counts each test as a failed sign-in, so repeated fresh profiles lock the user's account.
const localState = {password_manager: {os_password_blank: false, os_password_last_changed: String(2n ** 62n)}};

// Drop-in for chromium.launch(): a throwaway profile that already holds that answer.
export async function launchChromium(chromium, options = {}) {
	const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'aethercore-browser-'));
	const remove = () => fs.rmSync(profile, {recursive: true, force: true, maxRetries: 10, retryDelay: 100});
	try {
		fs.writeFileSync(path.join(profile, 'Local State'), JSON.stringify(localState));
		const context = await chromium.launchPersistentContext(profile, options);
		const browser = context.browser();
		if (!browser) {
			await context.close();
			throw new Error('This Playwright version does not expose the browser of a persistent context');
		}
		browser.close = async () => {
			await context.close();
			remove();
		};
		return browser;
	} catch (error) {
		remove();
		throw error;
	}
}
