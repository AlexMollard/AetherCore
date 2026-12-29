export function isHardwareAdapter(info) {
	if (!info || info.isFallbackAdapter === true) {
		return false;
	}
	const identity = [info.vendor, info.architecture, info.device, info.description].filter(Boolean).join(' ');
	if (/swiftshader|llvmpipe|lavapipe|software|microsoft basic render/i.test(identity)) {
		return false;
	}
	return /nvidia|intel|amd|radeon|apple|qualcomm|adreno|mali|\barm\b/i.test(identity);
}
