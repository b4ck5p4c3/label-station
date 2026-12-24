/**
 * @type {import('next').NextConfig}
 */
const nextConfig = {
  allowedDevOrigins: ['127.0.0.1', '**.local', '**.bksp.in', '10.*.*.*', '172.*.*.*', '192.168.*.*'],
  images: {
    unoptimized: true,
  },
  output: 'export',
}

export default nextConfig
