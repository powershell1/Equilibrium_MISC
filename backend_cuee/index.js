import * as dotenv from 'dotenv';
import http from 'http';
import express from 'express';
import { MongoClient, UUID } from 'mongodb';
import { Aedes } from 'aedes';
import net from 'net';

dotenv.config();

const app = express();
const port = 8888;
const mqttPort = 1883;

const uri = `mongodb+srv://admin:${process.env.MONGODB_DB_PASSWORD}@cluster0.1bf4f.mongodb.net/?appName=Cluster0`;

const authenticatedClients = new Map();

const mongoClient = new MongoClient(uri);
await mongoClient.connect();
const database = mongoClient.db('Equilibrium');
const usersCollection = database.collection('Users');
const measurementsCollection = database.collection('Measurement');

const MeasurementFrequency = {
  DAILY: 'daily',
  WEEKLY: 'weekly',
  MONTHLY: 'monthly',
  YEARLY: 'yearly'
};


class MeasurementData {
  constructor(voltage, current, frequency, activePower, powerFactor, activeEnergy) {
    this.voltage = voltage;
    this.current = current;
    this.frequency = frequency;
    this.activePower = activePower;
    this.powerFactor = powerFactor;
    this.activeEnergy = activeEnergy;
  }

  static fromPayload(payload) {
    try {
      const data = JSON.parse(payload);
      return new MeasurementData(
        data.voltage,
        data.current,
        data.frequency,
        data.activePower,
        data.powerFactor,
        data.activeEnergy
      );
    } catch (error) {
      console.error('Error parsing measurement data:', error);
      return null;
    }
  }
}

async function startServer() {
  const aedes = await Aedes.createBroker();

  // Require an auth key for MQTT connections
  aedes.authenticate = async (client, username, password, callback) => {
    const clientId = client.id;
    if (password) {
      const user = await usersCollection.findOne({ iot_auth: new UUID(password.toString()) });
      if (user) {
        console.log(user.userId);
        authenticatedClients.set(clientId, user.userId);
        callback(null, true); // Authorized
      } else {
        const error = new Error('Authentication failed');
        error.returnCode = 4;
        callback(error, null); // Denied
      }
    } else {
      const error = new Error('Authentication failed');
      error.returnCode = 4; // Bad username or password
      callback(error, null); // Denied
    }
  };

  // Listen to 'send-measurement' topic
  aedes.on('publish', async (packet, client) => {
    if (packet.topic === 'send-measurement' && authenticatedClients.has(client ? client.id : '')) {
      const payload = packet.payload.toString();
      const userId = authenticatedClients.get(client.id);
      const timestamp = new Date();
      const measurementData = MeasurementData.fromPayload(payload);
      const measurementRecord = {
        userId: userId,
        timestamp: timestamp,
        ...measurementData
      };
      await measurementsCollection.insertOne(measurementRecord);
      console.log(`[send-measurement] Received measurement from ${client.id} (User ID: ${userId}): ${payload}`);
    }
  });

  aedes.on('client', (client) => {
    console.log(`Client connected: ${client.id}`);
  });

  aedes.on('clientDisconnect', (client) => {
    console.log(`Client disconnected: ${client.id}`);
    authenticatedClients.delete(client.id);
  });

  app.use(express.json()); 
  app.use(express.urlencoded({ extended: true })); 

  // 1. Serve your web page
  app.get('/', (req, res) => {
    res.send(`
      <h1>MQTT Server Running</h1>
      <p>The broker is now running on raw TCP at <strong>mqtt://localhost:${mqttPort}</strong>.</p>
      <p><em>Note: Web browsers cannot establish raw TCP connections. Please use a desktop client like MQTTX, MQTT Explorer, or a Node.js script to connect and test.</em></p>
    `);
  });

  app.post('/api/login', async (req, res) => {
    const { email, password } = req.body;
    try {
      const user = await usersCollection.findOne({ email: email, password: password });
      if (user) {
        res.json({ success: true, message: 'Login successful', user_auth: user.user_auth, iot_auth: user.iot_auth });
      } else {
        res.json({ success: false, message: 'Invalid credentials' });
      }
    } catch (error) {
      console.error('Error connecting to MongoDB:', error);
      res.status(500).json({ success: false, message: 'Internal server error' });
    }
  });

  app.get('/api/measurements', async (req, res) => {
    const measurementFrequency = req.query.frequency;
    const authHeader = req.headers['authorization'];
    try {
      const user = await usersCollection.findOne({ user_auth: new UUID(authHeader) });
      if (!user) {
        return res.status(401).json({ success: false, message: 'Unauthorized' });
      }
      const userId = user.userId;
      let startDate;
      const now = new Date();
      switch (measurementFrequency.toLowerCase()) {
        case MeasurementFrequency.DAILY:
          startDate = new Date(now.getFullYear(), now.getMonth(), now.getDate());
          break;
        case MeasurementFrequency.WEEKLY:
          startDate = new Date(now.getFullYear(), now.getMonth(), now.getDate() - now.getDay());
          break;
        case MeasurementFrequency.MONTHLY:
          startDate = new Date(now.getFullYear(), now.getMonth(), 1);
          break;
        case MeasurementFrequency.YEARLY:
          startDate = new Date(now.getFullYear(), 0, 1);
          break;
        default:
          return res.status(400).json({ success: false, message: 'Invalid measurement frequency' });
      }
      const measurements = await measurementsCollection.find({ userId: userId, timestamp: { $gte: startDate } }).toArray();
      res.json({ success: true, measurements: measurements });
    } catch (error) {
      console.error('Error fetching measurements:', error);
      res.status(500).json({ success: false, message: 'Internal server error' });
    }
  });

  // 2. Create the HTTP server using the Express app
  const server = http.createServer(app);

  // 3. Create raw TCP MQTT server
  const mqttServer = net.createServer(aedes.handle);
  mqttServer.listen(mqttPort, () => {
    console.log(`MQTT Broker available at mqtt://localhost:${mqttPort}`);
  });

  server.listen(port, () => {
    console.log(`HTTP Server running at http://localhost:${port}`);
  });
}

startServer();
