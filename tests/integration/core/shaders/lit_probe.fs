#version 120
varying vec2 fragTexCoord;
varying vec4 fragColor;
varying vec3 fragNormal;
varying vec3 fragPosition;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
void main()
{
    vec4 tex = texture2D(texture0, fragTexCoord);
    vec3 n = normalize(fragNormal);
    float light = 0.35 + 0.65 * max(dot(n, normalize(vec3(0.4, 0.8, 0.5) - 0.0 * fragPosition)), 0.0);
    gl_FragColor = vec4(tex.rgb * colDiffuse.rgb * fragColor.rgb * light, tex.a * colDiffuse.a * fragColor.a);
}
