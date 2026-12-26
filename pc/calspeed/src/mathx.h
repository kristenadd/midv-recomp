// The game's vectors and matrices: a matrix is 3 x 3 by rows and is applied as M * v; rotate_x(m, a) makes m = Rx(a) * m, as
// the original's RotateX. The world: y points up; the view: x right, y up, z negative into the screen.
#pragma once
#include <cmath>

namespace cs {

constexpr float kPi = 3.1415927f;

struct Vec3
{
	float x = 0, y = 0, z = 0;
	Vec3 operator+(const Vec3 &b) const { return {x + b.x, y + b.y, z + b.z}; }
	Vec3 operator-(const Vec3 &b) const { return {x - b.x, y - b.y, z - b.z}; }
	Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
	Vec3 operator-() const { return {-x, -y, -z}; }
	Vec3 &operator+=(const Vec3 &b) { x += b.x; y += b.y; z += b.z; return *this; }
	Vec3 &operator-=(const Vec3 &b) { x -= b.x; y -= b.y; z -= b.z; return *this; }
	Vec3 &operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
};
inline float dot(const Vec3 &a, const Vec3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3 &a, const Vec3 &b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(const Vec3 &a) { return std::sqrt(dot(a, a)); }
inline Vec3 normalize(const Vec3 &a) { const float l = length(a); return l > 0 ? a * (1.0f / l) : a; }

struct Mat3
{
	float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
	Vec3 operator*(const Vec3 &v) const
	{
		return {v.x * m[0] + v.y * m[1] + v.z * m[2], v.x * m[3] + v.y * m[4] + v.z * m[5], v.x * m[6] + v.y * m[7] + v.z * m[8]};
	}
	Mat3 operator*(const Mat3 &b) const
	{
		Mat3 r;
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++) r.m[3 * i + j] = m[3 * i] * b.m[j] + m[3 * i + 1] * b.m[3 + j] + m[3 * i + 2] * b.m[6 + j];
		return r;
	}
	Mat3 transposed() const { Mat3 r; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r.m[3 * i + j] = m[3 * j + i]; return r; }
	Vec3 row(int i) const { return {m[3 * i], m[3 * i + 1], m[3 * i + 2]}; }
	Vec3 col(int i) const { return {m[i], m[3 + i], m[6 + i]}; }
};
inline Mat3 rot_x(float a) { const float c = std::cos(a), s = std::sin(a); return {{1, 0, 0, 0, c, -s, 0, s, c}}; }
inline Mat3 rot_y(float a) { const float c = std::cos(a), s = std::sin(a); return {{c, 0, s, 0, 1, 0, -s, 0, c}}; }
inline Mat3 rot_z(float a) { const float c = std::cos(a), s = std::sin(a); return {{c, -s, 0, s, c, 0, 0, 0, 1}}; }
inline Mat3 yxz(const Vec3 &a)   // CreateYXZMatrix: a the angles about x, y, z
{
	const float cx = std::cos(a.x), sx = std::sin(a.x), cy = std::cos(a.y), sy = std::sin(a.y), cz = std::cos(a.z), sz = std::sin(a.z);
	return {{cy * cz - sx * sy * sz, -cx * sz, sy * cz + sx * cy * sz, cy * sz + sx * sy * cz, cx * cz, sy * sz - sx * cy * cz, -cx * sy, sx, cx * cy}};
}

}   // namespace cs
